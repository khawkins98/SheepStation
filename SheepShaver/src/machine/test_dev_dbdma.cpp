#include "dev_dbdma.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

struct TestDbdmaMemory {
	uint8_t bytes[128];
};

static void put_le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put_le32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint16_t get_le16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }

static int test_memory(void *opaque, uint32_t address, void *buf, size_t len, int write)
{
	TestDbdmaMemory *memory = (TestDbdmaMemory *)opaque;
	if (address > sizeof memory->bytes || len > sizeof memory->bytes - address)
		return -1;
	if (write)
		memcpy(memory->bytes + address, buf, len);
	else
		memcpy(buf, memory->bytes + address, len);
	return 0;
}

static int test_input(DbdmaChannel *d, void *, int output, uint32_t address,
	                  uint32_t request, int is_last, uint32_t *residual)
{
	assert(!output && request == 6 && is_last);
	const uint8_t payload[] = { 'a', 't', 'a', 'p' };
	assert(DbdmaWriteGuest(d, address, payload, sizeof payload) == 0);
	*residual = 2;
	return 0;
}

// ---------------------------------------------------------------------------
// #2524 descriptor-engine contract (QEMU hw/misc/macio/mac_dbdma.c semantics).

struct BigMemory { uint8_t bytes[4096]; };
static int big_memory(void *opaque, uint32_t address, void *buf, size_t len, int write)
{
	BigMemory *m = (BigMemory *)opaque;
	if (address > sizeof m->bytes || len > sizeof m->bytes - address)
		return -1;
	if (write) memcpy(m->bytes + address, buf, len);
	else memcpy(buf, m->bytes + address, len);
	return 0;
}

// A device stream: `avail` bytes of a counting pattern, refusable as not-ready.
struct FakeStream { uint32_t avail; uint32_t served; bool ready; unsigned calls; };
static int stream_input(DbdmaChannel *d, void *opaque, int output, uint32_t address,
                        uint32_t request, int, uint32_t *residual)
{
	FakeStream *s = (FakeStream *)opaque;
	s->calls++;
	assert(!output);
	if (!s->ready || s->avail == 0)
		return DBDMA_XFER_NOT_READY;
	uint8_t tmp[4096];
	const uint32_t n = request < s->avail ? request : s->avail;
	assert(n <= sizeof tmp);
	for (uint32_t i = 0; i < n; i++) tmp[i] = (uint8_t)(s->served + i);
	assert(DbdmaWriteGuest(d, address, tmp, n) == 0);
	s->served += n;
	s->avail -= n;
	*residual = request - n;
	return DBDMA_XFER_OK;
}

static unsigned g_irqs;
static void count_irq(void *) { g_irqs++; }

static void put_desc(BigMemory *m, uint32_t at, uint16_t req, uint16_t cmd, uint32_t addr,
                     uint32_t dep)
{
	memset(m->bytes + at, 0, 16);
	put_le16(m->bytes + at + 0, req);
	put_le16(m->bytes + at + 2, cmd);
	put_le32(m->bytes + at + 4, addr);
	put_le32(m->bytes + at + 8, dep);
}

static void be_write(DbdmaChannel *d, uint32_t off, uint32_t natural)
{
	DbdmaWrite(d, d->base + off, 4, __builtin_bswap32(natural));
}
static uint32_t be_read(DbdmaChannel *d, uint32_t off)
{
	return __builtin_bswap32((uint32_t)DbdmaRead(d, d->base + off, 4));
}

static void fresh(DbdmaChannel *d, BigMemory *m, FakeStream *s)
{
	DbdmaReset(d, DBDMA_ATA_CORE99_BASE);
	memset(m, 0, sizeof *m);
	memset(s, 0, sizeof *s);
	DbdmaBindMemory(d, big_memory, m);
	DbdmaBindTransfer(d, stream_input, s);
	DbdmaBindIRQ(d, count_irq, NULL);
	g_irqs = 0;
}

static void test_engine_contract(void)
{
	DbdmaChannel d;
	BigMemory m;
	FakeStream s;

	// 1. Multi-descriptor transfer: two INPUT_MORE + INPUT_LAST + STOP move the
	//    stream contiguously, each completion writes res_count/xfer_status, and
	//    INTR_ALWAYS on the last descriptor raises exactly one interrupt.
	fresh(&d, &m, &s);
	s.ready = true; s.avail = 300;
	put_desc(&m, 0x00, 100, DBDMA_CMD_INPUT_MORE, 0x400, 0);
	put_desc(&m, 0x10, 100, DBDMA_CMD_INPUT_MORE, 0x464, 0);
	put_desc(&m, 0x20, 100, DBDMA_CMD_INPUT_LAST | 0x30, 0x4c8, 0);
	put_desc(&m, 0x30, 0, DBDMA_CMD_STOP, 0, 0);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	for (unsigned i = 0; i < 300; i++) assert(m.bytes[0x400 + i] == (uint8_t)i);
	assert(get_le16(m.bytes + 0x0c) == 0 && get_le16(m.bytes + 0x2c) == 0);
	assert(get_le16(m.bytes + 0x2e) & DBDMA_RUN);          // xfer_status = live status
	assert(g_irqs == 1 && d.irqs == 1);
	assert(d.descriptor_completions == 3 && d.transfer_bytes == 300);
	assert(be_read(&d, DBDMA_REG_STATUS) == DBDMA_RUN);    // STOP: ACTIVE clear, RUN kept
	assert(be_read(&d, DBDMA_REG_CMDPTR_LO) == 0x30);

	// 2. Device finishes early: the descriptor completes with its residual, and
	//    the next INPUT waits (ACTIVE, not DEAD) until the device kicks.
	fresh(&d, &m, &s);
	s.ready = true; s.avail = 60;
	put_desc(&m, 0x00, 100, DBDMA_CMD_INPUT_MORE, 0x400, 0);
	put_desc(&m, 0x10, 100, DBDMA_CMD_INPUT_LAST, 0x500, 0);
	put_desc(&m, 0x20, 0, DBDMA_CMD_STOP, 0, 0);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(get_le16(m.bytes + 0x0c) == 40);                // res_count = request - moved
	assert(d.not_ready == 1);
	assert(be_read(&d, DBDMA_REG_STATUS) == (DBDMA_RUN | DBDMA_ACTIVE));
	assert(be_read(&d, DBDMA_REG_CMDPTR_LO) == 0x10);
	// A CMDPTR write while ACTIVE is ignored (QEMU dbdma_write).
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0x200);
	assert(be_read(&d, DBDMA_REG_CMDPTR_LO) == 0x10);
	s.avail = 100;
	DbdmaKick(&d);
	assert(m.bytes[0x500] == 60 && get_le16(m.bytes + 0x1c) == 0);
	assert(be_read(&d, DBDMA_REG_STATUS) == DBDMA_RUN && d.kicks == 1);

	// 3. RUN before the device has data: nothing moves until the kick.
	fresh(&d, &m, &s);
	put_desc(&m, 0x00, 16, DBDMA_CMD_INPUT_LAST, 0x400, 0);
	put_desc(&m, 0x10, 0, DBDMA_CMD_STOP, 0, 0);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(d.transfer_bytes == 0 && d.not_ready == 1);
	s.ready = true; s.avail = 16;
	DbdmaKick(&d);
	assert(d.transfer_bytes == 16 && be_read(&d, DBDMA_REG_STATUS) == DBDMA_RUN);

	// 4. Branch: BR_ALWAYS jumps to cmd_dep and sets BT; a NOP with
	//    BR_IFSET evaluates (DEVSTAT & mask) == (value & mask).
	fresh(&d, &m, &s);
	s.ready = true; s.avail = 32;
	put_desc(&m, 0x00, 16, DBDMA_CMD_INPUT_MORE | 0x0c, 0x400, 0x100);
	put_desc(&m, 0x10, 0, DBDMA_CMD_STOP, 0, 0);            // skipped by the branch
	put_desc(&m, 0x100, 0, DBDMA_CMD_NOP | 0x04, 0, 0x200);  // IFSET: taken below
	put_desc(&m, 0x110, 0, DBDMA_CMD_STOP, 0, 0);
	put_desc(&m, 0x200, 16, DBDMA_CMD_INPUT_LAST, 0x420, 0);
	put_desc(&m, 0x210, 0, DBDMA_CMD_STOP, 0, 0);
	be_write(&d, DBDMA_REG_BRANCH_SEL, 0x00010001u);        // mask bit0, value 1
	be_write(&d, DBDMA_REG_STATUS, 0x0001u);                // DEVSTAT bit0 set
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(d.branches == 2 && d.transfer_bytes == 32);
	assert(m.bytes[0x420] == 16);
	assert(be_read(&d, DBDMA_REG_CMDPTR_LO) == 0x210);
	// IFCLR on the same condition is not taken: plain next.
	fresh(&d, &m, &s);
	put_desc(&m, 0x00, 0, DBDMA_CMD_NOP | 0x08, 0, 0x100);
	put_desc(&m, 0x10, 0, DBDMA_CMD_STOP, 0, 0);
	be_write(&d, DBDMA_REG_BRANCH_SEL, 0x00010001u);
	be_write(&d, DBDMA_REG_STATUS, 0x0001u);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(d.branches == 0 && be_read(&d, DBDMA_REG_CMDPTR_LO) == 0x10);

	// 5. Interrupt bits: NEVER raises nothing, IFSET/IFCLR follow INTR_SEL.
	fresh(&d, &m, &s);
	put_desc(&m, 0x00, 0, DBDMA_CMD_NOP | 0x00, 0, 0);
	put_desc(&m, 0x10, 0, DBDMA_CMD_NOP | 0x10, 0, 0);       // IFSET, cond true
	put_desc(&m, 0x20, 0, DBDMA_CMD_NOP | 0x20, 0, 0);       // IFCLR, cond true -> none
	put_desc(&m, 0x30, 0, DBDMA_CMD_STOP, 0, 0);
	be_write(&d, DBDMA_REG_INTR_SEL, 0x00020002u);
	be_write(&d, DBDMA_REG_STATUS, 0x0002u);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(g_irqs == 1 && d.descriptor_completions == 3);

	// 6. WAIT_ALWAYS holds the completion after the transfer; WAKE re-evaluates
	//    without moving the bytes a second time.
	fresh(&d, &m, &s);
	s.ready = true; s.avail = 16;
	put_desc(&m, 0x00, 16, DBDMA_CMD_INPUT_LAST | 0x02, 0x400, 0);  // WAIT_IFCLR
	put_desc(&m, 0x10, 0, DBDMA_CMD_STOP, 0, 0);
	be_write(&d, DBDMA_REG_WAIT_SEL, 0x00040004u);           // cond: DEVSTAT bit2 set
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(d.transfer_bytes == 16 && d.descriptor_completions == 0 && d.waiting);
	be_write(&d, DBDMA_REG_STATUS, 0x8000u | DBDMA_ACTIVE | 0x0004u);
	be_write(&d, DBDMA_REG_CONTROL, 0x10001000u);            // WAKE
	assert(d.descriptor_completions == 1 && !d.waiting && s.calls == 1);
	assert(d.transfer_bytes == 16);

	// 7. Kill paths: a non-stream key and a null buffer mark DEAD, clear ACTIVE,
	//    raise the interrupt; RUN 1->0 clears DEAD.
	fresh(&d, &m, &s);
	put_desc(&m, 0x00, 16, DBDMA_CMD_INPUT_LAST | 0x0600, 0x400, 0);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(be_read(&d, DBDMA_REG_STATUS) == (DBDMA_RUN | DBDMA_DEAD) && g_irqs == 1);
	be_write(&d, DBDMA_REG_CONTROL, 0x80000000u);
	assert(be_read(&d, DBDMA_REG_STATUS) == 0);
	fresh(&d, &m, &s);
	put_desc(&m, 0x00, 16, DBDMA_CMD_INPUT_LAST, 0, 0);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(be_read(&d, DBDMA_REG_STATUS) & DBDMA_DEAD);

	// 8. A branch-to-self NOP loop is bounded, not a hang.
	fresh(&d, &m, &s);
	put_desc(&m, 0x00, 0, DBDMA_CMD_NOP | 0x0c, 0, 0);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(d.branches == DBDMA_MAX_DESCRIPTORS_PER_RUN);
	assert(be_read(&d, DBDMA_REG_STATUS) & DBDMA_DEAD);
	puts("test_dev_dbdma: engine contract PASS");
}

struct LargeMemory {
	uint8_t bytes[131072];
};

static int large_memory(void *opaque, uint32_t address, void *buf, size_t len, int write)
{
	LargeMemory *m = (LargeMemory *)opaque;
	if (address > sizeof m->bytes || len > sizeof m->bytes - address)
		return -1;
	if (write) memcpy(m->bytes + address, buf, len);
	else memcpy(buf, m->bytes + address, len);
	return 0;
}

struct ZeroReqStream {
	uint32_t limit;       // max bytes to move in one transfer
	uint32_t saw_request;
	int      saw_output;
	uint8_t  sink[65536];
	bool     force_zero_progress;
};

static int zero_req_xfer(DbdmaChannel *d, void *opaque, int output, uint32_t address,
                         uint32_t request, int is_last, uint32_t *residual)
{
	(void)is_last;
	ZeroReqStream *s = (ZeroReqStream *)opaque;
	s->saw_request = request;
	s->saw_output = output;
	if (s->force_zero_progress) {
		*residual = request;
		return DBDMA_XFER_OK;
	}
	const uint32_t n = request < s->limit ? request : s->limit;
	if (output) {
		assert(DbdmaReadGuest(d, address, s->sink, n) == 0);
	} else {
		uint8_t src[65536];
		for (uint32_t i = 0; i < n; i++)
			src[i] = (uint8_t)((i * 13u + 5u) & 0xffu);
		assert(DbdmaWriteGuest(d, address, src, n) == 0);
	}
	*residual = request - n;
	return DBDMA_XFER_OK;
}

static void put_large_desc(LargeMemory *m, uint32_t at, uint16_t req, uint16_t cmd, uint32_t addr)
{
	memset(m->bytes + at, 0, 16);
	put_le16(m->bytes + at + 0, req);
	put_le16(m->bytes + at + 2, cmd);
	put_le32(m->bytes + at + 4, addr);
}

static void test_reqcount_zero_64k(void)
{
	static LargeMemory m;
	static ZeroReqStream s;
	DbdmaChannel d;

	// 1. INPUT_LAST with reqCount == 0 -> full 65,536 bytes, res_count == 0.
	memset(&m, 0, sizeof m);
	memset(&s, 0, sizeof s);
	s.limit = 65536u;
	DbdmaReset(&d, DBDMA_ATA_CORE99_BASE);
	DbdmaBindMemory(&d, large_memory, &m);
	DbdmaBindTransfer(&d, zero_req_xfer, &s);
	put_large_desc(&m, 0x00, 0, DBDMA_CMD_INPUT_LAST, 0x1000);
	put_large_desc(&m, 0x10, 0, DBDMA_CMD_STOP, 0);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(s.saw_request == 65536u && s.saw_output == 0);
	assert(d.transfer_bytes == 65536u && d.transfer_failures == 0);
	assert(get_le16(m.bytes + 0x0c) == 0);
	assert(be_read(&d, DBDMA_REG_STATUS) == DBDMA_RUN);
	for (uint32_t i = 0; i < 65536u; i++)
		assert(m.bytes[0x1000 + i] == (uint8_t)((i * 13u + 5u) & 0xffu));

	// 2. INPUT_LAST with reqCount == 0 -> partial 20,480 bytes, res_count == 45,056.
	memset(&m, 0, sizeof m);
	memset(&s, 0, sizeof s);
	s.limit = 20480u;
	DbdmaReset(&d, DBDMA_ATA_CORE99_BASE);
	DbdmaBindMemory(&d, large_memory, &m);
	DbdmaBindTransfer(&d, zero_req_xfer, &s);
	put_large_desc(&m, 0x00, 0, DBDMA_CMD_INPUT_LAST, 0x1000);
	put_large_desc(&m, 0x10, 0, DBDMA_CMD_STOP, 0);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(s.saw_request == 65536u && s.saw_output == 0);
	assert(d.transfer_bytes == 20480u && d.transfer_failures == 0);
	assert(get_le16(m.bytes + 0x0c) == (uint16_t)(65536u - 20480u));
	assert(be_read(&d, DBDMA_REG_STATUS) == DBDMA_RUN);
	for (uint32_t i = 0; i < 20480u; i++)
		assert(m.bytes[0x1000 + i] == (uint8_t)((i * 13u + 5u) & 0xffu));
	assert(m.bytes[0x1000 + 20480u] == 0);

	// 3. OUTPUT_LAST with reqCount == 0 -> full 65,536 bytes, res_count == 0.
	memset(&m, 0, sizeof m);
	memset(&s, 0, sizeof s);
	s.limit = 65536u;
	for (uint32_t i = 0; i < 65536u; i++)
		m.bytes[0x1000 + i] = (uint8_t)((i * 7u + 3u) & 0xffu);
	DbdmaReset(&d, DBDMA_ATA_CORE99_BASE);
	DbdmaBindMemory(&d, large_memory, &m);
	DbdmaBindTransfer(&d, zero_req_xfer, &s);
	put_large_desc(&m, 0x00, 0, DBDMA_CMD_OUTPUT_LAST, 0x1000);
	put_large_desc(&m, 0x10, 0, DBDMA_CMD_STOP, 0);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(s.saw_request == 65536u && s.saw_output == 1);
	assert(d.transfer_bytes == 65536u && d.transfer_failures == 0);
	assert(get_le16(m.bytes + 0x0c) == 0);
	assert(be_read(&d, DBDMA_REG_STATUS) == DBDMA_RUN);
	for (uint32_t i = 0; i < 65536u; i++)
		assert(s.sink[i] == (uint8_t)((i * 7u + 3u) & 0xffu));

	// 4. OUTPUT_LAST with reqCount == 0 -> partial 12,288 bytes, res_count == 53,248.
	memset(&m, 0, sizeof m);
	memset(&s, 0, sizeof s);
	s.limit = 12288u;
	for (uint32_t i = 0; i < 65536u; i++)
		m.bytes[0x1000 + i] = (uint8_t)((i * 11u + 1u) & 0xffu);
	DbdmaReset(&d, DBDMA_ATA_CORE99_BASE);
	DbdmaBindMemory(&d, large_memory, &m);
	DbdmaBindTransfer(&d, zero_req_xfer, &s);
	put_large_desc(&m, 0x00, 0, DBDMA_CMD_OUTPUT_LAST, 0x1000);
	put_large_desc(&m, 0x10, 0, DBDMA_CMD_STOP, 0);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(s.saw_request == 65536u && s.saw_output == 1);
	assert(d.transfer_bytes == 12288u && d.transfer_failures == 0);
	assert(get_le16(m.bytes + 0x0c) == (uint16_t)(65536u - 12288u));
	assert(be_read(&d, DBDMA_REG_STATUS) == DBDMA_RUN);
	for (uint32_t i = 0; i < 12288u; i++)
		assert(s.sink[i] == (uint8_t)((i * 11u + 1u) & 0xffu));

	// 5. reqCount == 0 returning DBDMA_XFER_OK with residual == 65536 kills the
	//    channel (zero progress must return DBDMA_XFER_NOT_READY instead).
	memset(&m, 0, sizeof m);
	memset(&s, 0, sizeof s);
	s.force_zero_progress = true;
	DbdmaReset(&d, DBDMA_ATA_CORE99_BASE);
	DbdmaBindMemory(&d, large_memory, &m);
	DbdmaBindTransfer(&d, zero_req_xfer, &s);
	put_large_desc(&m, 0x00, 0, DBDMA_CMD_INPUT_LAST, 0x1000);
	put_large_desc(&m, 0x10, 0, DBDMA_CMD_STOP, 0);
	be_write(&d, DBDMA_REG_CMDPTR_LO, 0);
	be_write(&d, DBDMA_REG_CONTROL, 0x80008000u);
	assert(be_read(&d, DBDMA_REG_STATUS) & DBDMA_DEAD);
	assert(d.transfer_failures == 1 && d.transfer_bytes == 0);
	puts("test_dev_dbdma: reqCount==0 64K PASS");
}

int main()
{
	DbdmaChannel d;
	DbdmaReset(&d, DBDMA_ATA_CORE99_BASE);

	// Exact KeyLargo AIM init sequence: BE stw 0x80 is a little-endian DBDMA
	// control mask of RUN with value zero. Initial status remains quiescent.
	DbdmaWrite(&d, d.base + DBDMA_REG_CONTROL, 4, 0x00000080u);
	assert(DbdmaRead(&d, d.base + DBDMA_REG_STATUS, 4) == 0);

	// Set RUN (mask+value), observe RUN|ACTIVE, then clear it again.
	DbdmaWrite(&d, d.base + DBDMA_REG_CONTROL, 4, 0x00800080u);
	assert(DbdmaRead(&d, d.base + DBDMA_REG_STATUS, 4) == 0x00840000u);
	DbdmaWrite(&d, d.base + DBDMA_REG_CONTROL, 4, 0x00000080u);
	assert(DbdmaRead(&d, d.base + DBDMA_REG_CONTROL, 4) == 0);
	assert(d.run_starts == 1 && d.run_stops == 1);

	// Command pointer is little-endian and 16-byte aligned by hardware.
	DbdmaWrite(&d, d.base + DBDMA_REG_CMDPTR_LO, 4, 0x78563412u);
	assert(DbdmaRead(&d, d.base + DBDMA_REG_CMDPTR_LO, 4) == 0x70563412u);

	// The model rejects width drift rather than silently treating it as DBDMA.
	assert(DbdmaRead(&d, d.base + DBDMA_REG_STATUS, 1) == 0xffffffffu);
	assert(DbdmaTakePendingWarning(&d) != NULL);
	assert(DbdmaTakePendingWarning(&d) == NULL);

	char stats[256];
	assert(DbdmaFormatStats(&d, stats, sizeof stats) > 0);
	assert(strstr(stats, "starts=1 stops=1") != NULL);

	// Descriptor memory is little-endian, even though the PPC register aperture
	// is accessed through big-endian stores. The executor is explicitly bound;
	// live ATA remains register-only until packet-DMA behavior is measured.
	TestDbdmaMemory memory = {};
	put_le16(memory.bytes + 0, 6);
	put_le16(memory.bytes + 2, DBDMA_CMD_INPUT_LAST);
	put_le32(memory.bytes + 4, 64);
	put_le16(memory.bytes + 16 + 2, DBDMA_CMD_STOP);
	DbdmaBindMemory(&d, test_memory, &memory);
	DbdmaBindTransfer(&d, test_input, NULL);
	DbdmaWrite(&d, d.base + DBDMA_REG_CMDPTR_LO, 4, 0x00000000u);
	DbdmaWrite(&d, d.base + DBDMA_REG_CONTROL, 4, 0x00800080u);
	assert(memcmp(memory.bytes + 64, "atap", 4) == 0);
	assert(get_le16(memory.bytes + 12) == 2);
	assert(d.descriptor_fetches == 2 && d.descriptor_completions == 1);
	assert(d.transfer_bytes == 4 && d.transfer_failures == 0);
	// QEMU stop(): STOP clears ACTIVE only; RUN stays set and the command
	// pointer stays on the STOP descriptor.
	assert(DbdmaRead(&d, d.base + DBDMA_REG_STATUS, 4) == 0x00800000u);
	assert(DbdmaRead(&d, d.base + DBDMA_REG_CMDPTR_LO, 4) == 0x10000000u);

	test_engine_contract();
	test_reqcount_zero_64k();
	puts("test_dev_dbdma: PASS");
	return 0;
}
