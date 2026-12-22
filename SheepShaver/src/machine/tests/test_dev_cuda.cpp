/* test_dev_cuda.cpp - M3b Wave 1 Task 1 conformance vectors (plan rev 2, BINDING).
 *
 * CV-0  sync/attention sequence (the live ORB=18338 frontier, boot-observed):
 *       DDRB=0x30, ORB 0x38 then 0x28 — TREQ must assert (derived bit 3 -> 0)
 *       per QEMU cuda_update() sync semantics, and negate when TACK negates.
 * CV-1  fresh device: derived ORB bit 3 == 1 (idle, no TREQ).
 * CV-2  GET_TIME full TIP/TACK/SR choreography; response
 *       [01 00 03 T>>24 T>>16 T>>8 T], TREQ asserted across response bytes and
 *       negated at the last byte.
 * CV-3  ADB Talk routes to the injected mock handler; success framed
 *       [00 00 cmd data...]; absent (-1) framed [00 02 cmd].
 * CV-4  autopoll on + no events => no spontaneous TREQ.
 * Plus per-command table tests (PRAM full-length round-trip, FILE_SERVER_FLAG
 * ack, unknown-command counter + warning latch) and the S3 §1.5 IFR-bit-2
 * poll sequence (RAISE/CLEAR seam flags).
 *
 * Oracle framing cross-checked against QEMU hw/misc/macio/cuda.c
 * @ de5d8bfd6105d3dd3ae668df9762df244a6d1506 and DingusPPC viacuda.cpp
 * @ 92bb6d10549529f9f4031a85c2bc136149535bdc (see dev_cuda.h header). */

#include "dev_cuda.h"
#include "adb_retire_gate.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <vector>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

// Fixed injected Mac time (m8: test injects a fixed value).
static uint32_t fixed_mac_time = 0xCAFE1234u;
static uint32_t fake_now_mac(void *) { return fixed_mac_time; }

// --- mock ADB handler (CV-3): keyboard at addr 2 answers Talk R3; addr 5 absent.
static int mock_calls = 0;
static uint8_t mock_last_cmd = 0;
static std::vector<uint8_t> mock_last_listen;
static int mock_adb(void *, uint8_t cmd, const uint8_t *listen, int listen_len,
                    uint8_t *reply, int reply_max)
{
	mock_calls++;
	mock_last_cmd = cmd;
	mock_last_listen.assign(listen, listen + listen_len);
	uint8_t addr = cmd >> 4;
	if (addr == 5) return -1;                       // absent device
	if ((cmd & 0x0F) == 0x0F) {                     // Talk R3
		assert(reply_max >= 2);
		reply[0] = addr; reply[1] = 0x01;           // [devaddr, handler_id]
		return 2;
	}
	return 0;                                       // success, no data
}

static CudaDevice cuda;

struct SystemControlProbe {
	int calls;
	uint8_t last_command;
};

static void mock_system_control(void *opaque, uint8_t command)
{
	SystemControlProbe *probe = (SystemControlProbe *)opaque;
	probe->calls++;
	probe->last_command = command;
}

// --- host-side choreography helpers (the 68k engine's view) -------------------
// Track the host's stored ORB bits (4/5 outputs) like the VIA would store them.
static uint8_t host_orb = 0x38;     // idle: TACK+TIP negated (boot-observed)
static uint8_t host_acr = 0x00;

static uint8_t orb_write(uint8_t v) { host_orb = v; return CudaORBWritten(&cuda, v, host_acr); }
static int     treq_bit()           { return (CudaDeriveORB(&cuda, host_orb) >> 3) & 1; }

// Send a complete host->Cuda packet (write SR, assert TIP, toggle TACK per
// byte, negate TIP+TACK to commit).  Asserts the IFR.2 RAISE/CLEAR seam flags
// at every step (the S3 §1.5 IFR-bit-2 poll sequence).
static void send_packet(const uint8_t *data, int len)
{
	host_acr = 0x10;                              // shift out (host->Cuda)
	uint8_t f = CudaSRWritten(&cuda, data[0]);
	CHECK(f & CUDA_SEAM_CLEAR_SR_INT);            // M4: SR access clears IFR.2
	f = orb_write(0x18);                          // assert TIP (TACK negated)
	CHECK(f == CUDA_SEAM_NONE);                   // CV-10: raises are DEFERRED
	CHECK(CudaSettle(&cuda) & CUDA_SEAM_RAISE_SR_INT);  // delivered at IFR poll
	uint8_t tack = CUDA_TACK;
	for (int i = 1; i < len; i++) {
		f = CudaSRWritten(&cuda, data[i]);
		CHECK(f & CUDA_SEAM_CLEAR_SR_INT);
		tack ^= CUDA_TACK;                        // toggle TACK = capture edge
		f = orb_write((uint8_t)(0x08 | tack));    // TIP stays asserted (bit5=0)
		CHECK(f == CUDA_SEAM_NONE);
		CHECK(CudaSettle(&cuda) & CUDA_SEAM_RAISE_SR_INT);
	}
	(void)orb_write(0x38);                        // negate TIP+TACK: commit (C2)
	// "always an IRQ at the end of transfer" (QEMU): drain the deferred raise
	// like the guest's post-commit IFR poll would.
	CHECK(CudaSettle(&cuda) & CUDA_SEAM_RAISE_SR_INT);
}

// Read a full Cuda->host response (assert TIP, read SR, toggle TACK until TREQ
// negates, then negate TIP).  Returns the framed bytes.
static std::vector<uint8_t> read_response()
{
	std::vector<uint8_t> out;
	if (treq_bit() != 0) return out;              // nothing pending
	host_acr = 0x00;                              // shift in (Cuda->host)
	uint8_t f = orb_write(0x18);                  // assert TIP: byte 0 -> SR
	CHECK(f == CUDA_SEAM_NONE);                   // CV-10: raises are DEFERRED
	CHECK(CudaSettle(&cuda) & CUDA_SEAM_RAISE_SR_INT);
	uint8_t tack = CUDA_TACK;
	for (;;) {
		uint8_t b;
		f = CudaSRRead(&cuda, &b);
		CHECK(f & CUDA_SEAM_CLEAR_SR_INT);
		out.push_back(b);
		if (treq_bit() == 1) break;               // TREQ negated at last byte
		tack ^= CUDA_TACK;
		f = orb_write((uint8_t)(0x08 | tack));
		CHECK(f == CUDA_SEAM_NONE);
		CHECK(CudaSettle(&cuda) & CUDA_SEAM_RAISE_SR_INT);
	}
	(void)orb_write(0x38);                        // end transaction
	CHECK(treq_bit() == 1);                       // back to idle
	(void)CudaSettle(&cuda);                      // drain the end-of-transfer raise
	return out;
}

static std::vector<uint8_t> roundtrip(const std::vector<uint8_t> &pkt)
{
	send_packet(pkt.data(), (int)pkt.size());
	CHECK(treq_bit() == 0);                       // C2: response pending at commit
	return read_response();
}

// --- S4 timer-delayed SR-int delivery seam fakes (CudaBindTimerDelivery) ------
// A fake one-shot scheduler (captures the most recent armed callback) and a fake
// VIA latch (records the IFR bits delivered out-of-band).  Used to exercise the
// gated-ON path; the default unbound path is the byte-identical lazy backstop.
struct FakeSched { uint64_t delay; void (*cb)(void *); void *opaque; int arms; };
static FakeSched g_fs;
static void fake_schedule(void *o, uint64_t d, void (*cb)(void *), void *cbo)
{
	FakeSched *s = (FakeSched *)o;
	s->delay = d; s->cb = cb; s->opaque = cbo; s->arms++;
}
struct FakeLatch { uint8_t bits; int calls; };
static FakeLatch g_fl;
static void fake_latch(void *o, uint8_t bits)
{
	FakeLatch *l = (FakeLatch *)o;
	l->bits |= bits; l->calls++;
}
// One ORB write that lands in the sync/attention branch (TIP stays negated, TACK
// toggles vs the last image) — the simplest deterministic edge that arms an SR
// int.  Toggling TACK each call keeps successive calls on the arming path.
static uint8_t sync_arm(CudaDevice *c)
{
	uint8_t tack = (c->last_b & CUDA_TACK) ? 0x00 : CUDA_TACK;  // opposite of last
	return CudaORBWritten(c, (uint8_t)(CUDA_TIP | tack), 0x00);
}

// Settable via the statics below. Only g_adb_addr is present; 0 means no fresh
// input and >0 means that many bytes of adb_extra ride the packet.
static int     g_adb_ret;
static uint8_t g_adb_extra[8];
static int     g_adb_extra_len;
static uint8_t g_adb_addr;
static bool    g_adb_present;
static int autopoll_adb_fake(void *, uint8_t cmd, const uint8_t *, int,
                             uint8_t *reply, int reply_max)
{
	CHECK((cmd & 0x0f) == 0x0c);   // Talk R0
	if (!g_adb_present || (cmd >> 4) != g_adb_addr) return -1;
	CHECK(g_adb_extra_len <= reply_max);
	memcpy(reply, g_adb_extra, (size_t)g_adb_extra_len);
	return g_adb_ret;
}

// #2565 retire-gate fixture: a keyboard at address 2 backed by a FIFO, standing in
// for the hardware key ring. Each Talk R0 pops one edge, so a call is a dequeue.
static std::vector<uint8_t> g_keyq;
static int g_keyq_talks = 0;
static int keyq_adb_fake(void *, uint8_t cmd, const uint8_t *, int, uint8_t *reply, int)
{
	if ((cmd >> 4) != 2 || (cmd & 0x0f) != 0x0c) return -1;
	g_keyq_talks++;
	if (g_keyq.empty()) return 0;
	reply[0] = g_keyq.front();
	reply[1] = 0xff;
	g_keyq.erase(g_keyq.begin());
	return 2;
}

int main()
{
	// ---- CV-1: fresh device, derived ORB bit 3 == 1 (idle) ----
	CudaReset(&cuda, fake_now_mac, 0);
	CHECK(treq_bit() == 1);
	// C1: derivation overrides whatever bit 3 the stored byte carries (RMW-safe)
	CHECK(((CudaDeriveORB(&cuda, 0x00) >> 3) & 1) == 1);
	CHECK((CudaDeriveORB(&cuda, 0x30) & 0x30) == 0x30);   // bits 4/5 pass through

	// ---- CV-0: sync/attention sequence (boot-observed: DDRB=0x30, 0x38, 0x28) ----
	uint8_t f = orb_write(0x38);                  // idle write: no edge, no raise
	CHECK(f == CUDA_SEAM_NONE);
	f = orb_write(0x28);                          // TACK asserted, TIP negated
	// QEMU cuda_update sync semantics: TREQ mirrors TACK while TIP negated.
	CHECK(treq_bit() == 0);                       // the 18338-poll terminates
	CHECK(f == CUDA_SEAM_NONE);                   // CV-10: raise NOT eager
	CHECK(CudaSettle(&cuda) & CUDA_SEAM_RAISE_SR_INT);  // attention ack (SR int)
	CHECK(CudaSettle(&cuda) == CUDA_SEAM_NONE);   // consume-once: no double raise
	f = orb_write(0x38);                          // host negates TACK: sync done
	CHECK(treq_bit() == 1);                       // back to idle
	CHECK(f == CUDA_SEAM_NONE);
	CHECK(CudaSettle(&cuda) & CUDA_SEAM_RAISE_SR_INT);
	CHECK(cuda.syncs == 1);

	// ---- CV-10: deferred SR-int delivery (M3b Wave-1 acceptance frontier) ----
	// ROM 9.0.1 startup sync at 0x9584 (68k, guest 0x50009584): after TACK
	// negate + the sync-byte SR read (0x9602), the ROM waits AGAIN for IFR.2
	// with a 15000-poll budget (0x960e) before declaring the Cuda dead (parks
	// at 0x9754 'bra.b *').  On hardware/QEMU the post-edge SR int arrives
	// ~20us AFTER that SR read (QEMU cuda_delay_set_sr_int, sr_delay_ns).
	// Lazy-model equivalent: edge raises latch in sr_int_pending and deliver
	// ONLY at the IFR-read surface (CudaSettle); SR access must NOT consume an
	// undelivered pending raise.
	f = orb_write(0x28);                          // TACK assert   (ROM 0x95be)
	CHECK(treq_bit() == 0);                       // TREQ-assert poll (0x95c4)
	CHECK(CudaSettle(&cuda) & CUDA_SEAM_RAISE_SR_INT);  // IFR wait #1 (0x95da)
	f = orb_write(0x38);                          // TACK negate   (0x95ec)
	CHECK(treq_bit() == 1);                       // TREQ-negate poll (0x95f2)
	{
		uint8_t sync_byte;
		f = CudaSRRead(&cuda, &sync_byte);        // sync-byte read (0x9602)
		CHECK(f & CUDA_SEAM_CLEAR_SR_INT);        // clears the LATCHED IFR.2 only
	}
	// THE FRONTIER: the 0x960e wait must still see the negate-edge raise.
	CHECK(CudaSettle(&cuda) & CUDA_SEAM_RAISE_SR_INT);
	CHECK(CudaSettle(&cuda) == CUDA_SEAM_NONE);   // consume-once
	CHECK(cuda.syncs == 2);

	// ---- CV-2: GET_TIME full choreography ----
	{
		const uint8_t pkt[] = { CUDA_PKT_PSEUDO, CUDA_CMD_GET_TIME };
		send_packet(pkt, 2);
		CHECK(treq_bit() == 0);                   // C2: TREQ asserted at commit

		// Scripted read with per-byte TREQ checks (asserted across response
		// bytes, negated at the last byte load).
		host_acr = 0x00;
		(void)orb_write(0x18);                    // TIP asserted: byte 0 in SR
		uint8_t expect[7] = { CUDA_PKT_PSEUDO, 0x00, CUDA_CMD_GET_TIME,
		                      (uint8_t)(fixed_mac_time >> 24), (uint8_t)(fixed_mac_time >> 16),
		                      (uint8_t)(fixed_mac_time >> 8),  (uint8_t)fixed_mac_time };
		uint8_t tack = CUDA_TACK;
		for (int i = 0; i < 7; i++) {
			uint8_t b;
			(void)CudaSRRead(&cuda, &b);
			CHECK(b == expect[i]);
			if (i < 6) {
				CHECK(treq_bit() == 0);           // more bytes: TREQ stays low
				tack ^= CUDA_TACK;
				(void)orb_write((uint8_t)(0x08 | tack));
			}
		}
		CHECK(treq_bit() == 1);                   // negated after the last byte
		(void)orb_write(0x38);
		CHECK(treq_bit() == 1);
		CHECK(cuda.cmd_get_time == 1);
	}

	// SET_TIME shifts the GET_TIME result by the delta (QEMU tick_offset model).
	{
		uint32_t t2 = fixed_mac_time + 1000;
		std::vector<uint8_t> pkt = { CUDA_PKT_PSEUDO, CUDA_CMD_SET_TIME,
			(uint8_t)(t2 >> 24), (uint8_t)(t2 >> 16), (uint8_t)(t2 >> 8), (uint8_t)t2 };
		std::vector<uint8_t> r = roundtrip(pkt);
		CHECK(r.size() == 3 && r[0] == CUDA_PKT_PSEUDO && r[1] == 0 && r[2] == CUDA_CMD_SET_TIME);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_GET_TIME });
		CHECK(r.size() == 7);
		uint32_t got = ((uint32_t)r[3] << 24) | ((uint32_t)r[4] << 16) | ((uint32_t)r[5] << 8) | r[6];
		CHECK(got == t2);
		CHECK(cuda.cmd_set_time == 1);
	}

	// ---- CV-3: ADB packets via the injected mock handler ----
	CudaBindADB(&cuda, mock_adb, 0);
	{
		// Talk R3 at addr 2 (cmd 0x2F): success framing [00 00 2F 02 01]
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_ADB, 0x2F });
		CHECK(mock_calls == 1 && mock_last_cmd == 0x2F && mock_last_listen.empty());
		CHECK(r.size() == 5);
		CHECK(r[0] == CUDA_PKT_ADB && r[1] == 0x00 && r[2] == 0x2F);
		CHECK(r[3] == 0x02 && r[4] == 0x01);
		CHECK(cuda.cmd_adb == 1);

		// Absent device (addr 5, Talk R0, cmd 0x5C): timeout framing [00 02 5C]
		r = roundtrip({ CUDA_PKT_ADB, 0x5C });
		CHECK(r.size() == 3);
		CHECK(r[0] == CUDA_PKT_ADB && r[1] == 0x02 && r[2] == 0x5C);
		CHECK(cuda.adb_absent == 1);

		// Listen payload passes through to the handler (addr 2 Listen R3 = 0x2B)
		r = roundtrip({ CUDA_PKT_ADB, 0x2B, 0x03, 0xFE });
		CHECK(mock_last_cmd == 0x2B);
		CHECK(mock_last_listen.size() == 2 && mock_last_listen[0] == 0x03 && mock_last_listen[1] == 0xFE);
		CHECK(r.size() == 3 && r[0] == CUDA_PKT_ADB && r[1] == 0x00 && r[2] == 0x2B);
	}

	// ---- CV-4: autopoll on + no events => no spontaneous TREQ ----
	{
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_AUTOPOLL, 0x01 });
		CHECK(r.size() == 3 && r[1] == 0x00);
		CHECK(cuda.autopoll_on == 1);
		CHECK(cuda.cmd_autopoll == 1);
		CHECK(treq_bit() == 1);                   // silent: nothing pending
		CHECK(CudaSettle(&cuda) == CUDA_SEAM_NONE);
		CHECK(treq_bit() == 1);                   // still silent after settles
	}

	// ---- per-command table ----
	// SET_AUTO_RATE / GET_AUTO_RATE
	{
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_SET_AUTO_RATE, 0x08 });
		CHECK(r.size() == 3 && r[1] == 0);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_GET_AUTO_RATE });
		CHECK(r.size() == 4 && r[3] == 0x08);
		// rate 0 = bad parameter (QEMU cuda_cmd_set_autorate): error packet
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_SET_AUTO_RATE, 0x00 });
		CHECK(r.size() == 4);
		CHECK(r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_BAD_ARGS);     // QEMU code 5
		CHECK(r[2] == CUDA_PKT_PSEUDO && r[3] == CUDA_CMD_SET_AUTO_RATE);
		CHECK(cuda.cmd_bad_param == 1);
	}
	// SET/GET_DEVICE_LIST
	{
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_SET_DEVICE_LIST, 0xA5, 0x5A });
		CHECK(r.size() == 3 && r[1] == 0);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_GET_DEVICE_LIST });
		CHECK(r.size() == 5 && r[3] == 0xA5 && r[4] == 0x5A);
	}
	// FILE_SERVER_FLAG ack
	{
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_FILE_SERVER_FLAG, 0x01 });
		CHECK(r.size() == 3 && r[0] == CUDA_PKT_PSEUDO && r[1] == 0 && r[2] == CUDA_CMD_FILE_SERVER_FLAG);
		CHECK(cuda.file_server_flag == 1);
	}
	// SET_POWER_MESSAGES ack
	{
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_SET_POWER_MESSAGES, 0x00 });
		CHECK(r.size() == 3 && r[1] == 0);
	}
	// RESET_SYSTEM / POWERDOWN: unbound path ACKs + latches a loud-log, no action
	{
		(void)CudaTakePendingWarning(&cuda);      // drain any earlier latch
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_RESET_SYSTEM });
		CHECK(r.size() == 3 && r[1] == 0);
		CHECK(cuda.resets_latched == 1);
		const char *w = CudaTakePendingWarning(&cuda);
		CHECK(w != 0);
		CHECK(CudaTakePendingWarning(&cuda) == 0);    // one-shot
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_POWERDOWN });
		CHECK(r.size() == 3 && r[1] == 0);
		CHECK(cuda.powerdowns_latched == 1);
	}
	// PRAM full-length round-trip (m9): WRITE_PRAM then READ_PRAM from 0.
	{
		std::vector<uint8_t> wr = { CUDA_PKT_PSEUDO, CUDA_CMD_WRITE_PRAM, 0x00, 0x10,
		                            0xDE, 0xAD, 0xBE, 0xEF };
		std::vector<uint8_t> r = roundtrip(wr);
		CHECK(r.size() == 3 && r[1] == 0);
		CHECK(cuda.cmd_pram_write == 1);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_PRAM, 0x00, 0x00 });
		CHECK(r.size() == 3 + 256);               // FULL-LENGTH from addr 0
		CHECK(r[0] == CUDA_PKT_PSEUDO && r[1] == 0 && r[2] == CUDA_CMD_READ_PRAM);
		CHECK(r[3 + 0x10] == 0xDE && r[3 + 0x11] == 0xAD);
		CHECK(r[3 + 0x12] == 0xBE && r[3 + 0x13] == 0xEF);
		CHECK(r[3 + 0x14] == 0x00);               // zero-init elsewhere
		// partial read: full-length from addr to end of PRAM
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_PRAM, 0x00, 0x10 });
		CHECK((int)r.size() == 3 + 256 - 0x10);
		CHECK(r[3] == 0xDE);
		// out-of-range address: bad parameter
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_PRAM, 0x01, 0x00 });
		CHECK(r.size() == 4 && r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_BAD_PAR);
	}
	// MCU_MEM variants: PRAM window at 0x100 (DingusPPC)
	{
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_WRITE_MCU_MEM,
		                                     0x01, 0x20, 0x77 });
		CHECK(r.size() == 3 && r[1] == 0);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_MCU_MEM, 0x01, 0x20 });
		CHECK((int)r.size() == 3 + 256 - 0x20);
		CHECK(r[3] == 0x77);
		// and it is the same PRAM array READ_PRAM sees
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_PRAM, 0x00, 0x20 });
		CHECK(r[3] == 0x77);
		// Cuda FW ROM region: version blob (DingusPPC fake, 7 bytes)
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_MCU_MEM, 0x0F, 0x00 });
		CHECK(r.size() == 3 + 7);
		// --- MCU internal RAM (0x00..0xFF): the live boot's probe cycle reads
		// 0x00A1, writes it, and re-reads each cycle (NS_CUDA_TRACE evidence,
		// loop-ender root cause).  An EMPTY reply ("the boot never reads them")
		// was falsified — replies must carry data; writes must stick. ---
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_MCU_MEM, 0x00, 0xA1 });
		CHECK((int)r.size() == 3 + 256 - 0xA1);    // window-to-end, zeros
		CHECK(r[3] == 0x00);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_WRITE_MCU_MEM, 0x00, 0xA1, 0x5A });
		CHECK(r.size() == 3 && r[1] == 0);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_MCU_MEM, 0x00, 0xA1 });
		CHECK(r[3] == 0x5A);                       // write-then-readback sticks
		// MCU RAM is NOT the PRAM array (distinct stores)
		CHECK(cuda.pram[0xA1] == 0x00);
		// Unmapped middle window (boot reads 0x0B00): non-empty zeros
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_MCU_MEM, 0x0B, 0x00 });
		CHECK(r.size() > 3);
		CHECK(r[3] == 0x00);
	}
	// Unknown pseudo command: error packet + counter + warning latch
	{
		(void)CudaTakePendingWarning(&cuda);
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, 0x5E });
		CHECK(r.size() == 4);
		CHECK(r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_BAD_CMD);
		CHECK(r[2] == CUDA_PKT_PSEUDO && r[3] == 0x5E);
		CHECK(cuda.cmd_unknown == 1);
		CHECK(CudaTakePendingWarning(&cuda) != 0);
		// ONE_SECOND_MODE (0x1B) is deliberately absent (plan m2): unknown path
		r = roundtrip({ CUDA_PKT_PSEUDO, 0x1B, 0x01 });
		CHECK(r.size() == 4 && r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_BAD_CMD);
		CHECK(cuda.cmd_unknown == 2);
	}
	// Unknown packet type / runt packet
	{
		std::vector<uint8_t> r = roundtrip({ 0x07, 0x00 });     // bogus type
		CHECK(r.size() == 4 && r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_BAD_PKT);
		CHECK(r[2] == 0x07);
		// 1-byte packet: bad size (DingusPPC CUDA_ERR_BAD_SIZE)
		host_acr = 0x10;
		(void)CudaSRWritten(&cuda, CUDA_PKT_PSEUDO);
		(void)orb_write(0x18);
		(void)orb_write(0x38);                    // commit with in_count == 1
		CHECK(treq_bit() == 0);
		r = read_response();
		CHECK(r.size() >= 2 && r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_BAD_SIZE);
	}
	// Wrong arg count on a strict command (QEMU handler false => error 5)
	{
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_GET_TIME, 0xFF });
		CHECK(r.size() == 4 && r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_BAD_ARGS);
		CHECK(r[2] == CUDA_PKT_PSEUDO && r[3] == CUDA_CMD_GET_TIME);
	}
	// Abandoned read: host ends the transaction mid-response — remainder is
	// dropped and TREQ negates (DingusPPC end-of-transaction semantics).
	{
		static const uint8_t gt_pkt[] = { CUDA_PKT_PSEUDO, CUDA_CMD_GET_TIME };
		send_packet(gt_pkt, 2);
		CHECK(treq_bit() == 0);
		host_acr = 0x00;
		(void)orb_write(0x18);                    // read byte 0 only
		uint8_t b; (void)CudaSRRead(&cuda, &b);
		CHECK(b == CUDA_PKT_PSEUDO);
		(void)orb_write(0x38);                    // negate TIP: abandon
		CHECK(treq_bit() == 1);                   // no stuck TREQ
	}
	// Untouched response survives an idle transaction-end (host must come back).
	{
		static const uint8_t gt_pkt[] = { CUDA_PKT_PSEUDO, CUDA_CMD_GET_TIME };
		send_packet(gt_pkt, 2);
		CHECK(treq_bit() == 0);
		std::vector<uint8_t> r = read_response(); // now actually read it
		CHECK(r.size() == 7);
	}
	// Sync arriving MID-pending-response: the TACK-negate edge of the sync
	// clears TREQ, but the next idle ORB write with the untouched queued
	// response must RE-assert it (pins the "keep signalling" branch — QEMU
	// "signal if there is data to read"; carried review follow-up).
	{
		static const uint8_t gt_pkt[] = { CUDA_PKT_PSEUDO, CUDA_CMD_GET_TIME };
		send_packet(gt_pkt, 2);
		CHECK(treq_bit() == 0);                   // response pending, untouched
		(void)orb_write(0x28);                    // sync: TACK asserts, TIP negated
		CHECK(treq_bit() == 0);                   // mirror keeps TREQ low
		(void)orb_write(0x38);                    // sync end: TACK negates -> TREQ clears
		(void)orb_write(0x38);                    // idle write, response still queued
		CHECK(treq_bit() == 0);                   // TREQ re-asserted: host comes back
		std::vector<uint8_t> r = read_response();
		CHECK(r.size() == 7);                     // response survived the sync
		CHECK(treq_bit() == 1);
	}
	// No ADB handler bound => absent framing (defensive)
	{
		CudaBindADB(&cuda, 0, 0);
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_ADB, 0x2F });
		CHECK(r.size() == 3 && r[0] == CUDA_PKT_ADB && r[1] == 0x02 && r[2] == 0x2F);
		CudaBindADB(&cuda, mock_adb, 0);
	}
	// READ_WRITE_I2C (0x22) — M3b Wave-1 acceptance frontier (boot retried it
	// 9108x as unknown).  Oracle: DingusPPC viacuda.cpp @ 92bb6d1
	// i2c_simple_transaction — packet [01 22 addr data...], addr = (7-bit dev
	// addr << 1) | RW (1 = read).  No I2C devices are modeled (stop-rule), so
	// every transaction is "Unsupported I2C device" => error_response(
	// CUDA_ERR_I2C = 5): reply [02 05 01 22].  (QEMU @ de5d8bfd does NOT
	// implement 0x22 — it would frame error 2 "unknown command"; the DingusPPC
	// framing is the one that names the real failure.)
	{
		(void)CudaTakePendingWarning(&cuda);
		uint64_t unk_before = cuda.cmd_unknown;
		// read probe at 7-bit addr 0x50 (SPD DIMM slot 0 on DingusPPC
		// Yosemite): addr byte = 0x50<<1 | 1 = 0xA1
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_WRITE_I2C, 0xA1 });
		CHECK(r.size() == 4);
		CHECK(r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_I2C);
		CHECK(r[2] == CUDA_PKT_PSEUDO && r[3] == CUDA_CMD_READ_WRITE_I2C);
		CHECK(cuda.cmd_i2c == 1 && cuda.i2c_absent == 1);
		CHECK(cuda.cmd_unknown == unk_before);    // implemented: NOT unknown
		CHECK(CudaTakePendingWarning(&cuda) != 0);    // first-touch latch
		// write form (RW bit 0) to another address: same absent framing
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_WRITE_I2C, 0x50, 0x12, 0x34 });
		CHECK(r.size() == 4 && r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_I2C);
		CHECK(cuda.cmd_i2c == 2 && cuda.i2c_absent == 2);
		// runt (no addr byte): bad args (DingusPPC reads in_buf[2] blind; we
		// validate — same wire code 5, distinguished by the counter)
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_WRITE_I2C });
		CHECK(r.size() == 4 && r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_BAD_ARGS);
		CHECK(cuda.cmd_i2c == 2);                 // not counted as an i2c txn
		// capture-only telemetry: distinct raw addr bytes latched (probe map)
		CHECK(cuda.i2c_addr_count == 2);
		CHECK(cuda.i2c_addrs[0] == 0xA1 && cuda.i2c_addrs[1] == 0x50);
		// repeat probe: no duplicate latch
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_READ_WRITE_I2C, 0xA1 });
		CHECK(cuda.i2c_addr_count == 2 && cuda.cmd_i2c == 3);
		// stats surface the i2c counters + the probe map
		// Sized like the production callers: the stats line grew again when the
		// autopoll busy-cause split was added, and a short buffer silently
		// truncates the tail fields this test asserts on.
		char ibuf[1024];
		CHECK(CudaFormatStats(&cuda, ibuf, sizeof(ibuf)) > 0);
		CHECK(strstr(ibuf, "i2c=3 i2c_absent=3(addrs=A1,50)") != 0);
	}

	// COMB_FMT_I2C (0x25) — issued by the live boot once per I2C probe cycle
	// (686x in the first post-0x22 acceptance boot).  Oracle: DingusPPC
	// i2c_comb_transaction @ 92bb6d1 — packet [01 25 dev_addr sub_addr
	// dev_addr1 data...]; dev_addr/dev_addr1 must match in bits 7:1 (else
	// CUDA_ERR_I2C), then start_transaction fails for absent devices =>
	// error_response(CUDA_ERR_I2C).  Reply [02 05 01 25].
	{
		uint64_t i2c_before = cuda.cmd_i2c, abs_before = cuda.i2c_absent;
		uint64_t unk_before = cuda.cmd_unknown, bad_before = cuda.cmd_bad_param;
		// combined read: write-addr 0x90, sub-addr 0x00, read-addr 0x91
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_COMB_FMT_I2C,
		                                     0x90, 0x00, 0x91 });
		CHECK(r.size() == 4);
		CHECK(r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_I2C);
		CHECK(r[2] == CUDA_PKT_PSEUDO && r[3] == CUDA_CMD_COMB_FMT_I2C);
		CHECK(cuda.cmd_i2c == i2c_before + 1 && cuda.i2c_absent == abs_before + 1);
		CHECK(cuda.cmd_unknown == unk_before);    // implemented: NOT unknown
		// dev_addr mismatch (bits 7:1 differ): oracle errors BEFORE the bus
		// lookup — same wire code, NOT an absent-device count
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_COMB_FMT_I2C, 0x90, 0x00, 0xA1 });
		CHECK(r.size() == 4 && r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_I2C);
		CHECK(cuda.i2c_absent == abs_before + 1);
		CHECK(cuda.cmd_bad_param == bad_before + 1);
		// runt (needs dev_addr, sub_addr, dev_addr1): bad args
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_COMB_FMT_I2C, 0x90 });
		CHECK(r.size() == 4 && r[0] == CUDA_PKT_ERROR && r[1] == CUDA_ERR_BAD_ARGS);
		// counter pin (4e544aff review minor 1): BAD_ARGS == ERR_I2C == 5 on
		// the wire, so deleting the runt guard would route through the
		// stale-in_buf mismatch branch with IDENTICAL bytes — only cmd_i2c
		// can tell (guard rejects BEFORE counting: +2; deleted guard: +3).
		// bad_param: +1 mismatch above, +1 the runt's bad_args path.
		CHECK(cuda.cmd_i2c == i2c_before + 2);
		CHECK(cuda.cmd_bad_param == bad_before + 2);
		// probe map latches the combined address too (raw dev_addr byte)
		// Sized like the production callers: the stats line grew again when the
		// autopoll busy-cause split was added, and a short buffer silently
		// truncates the tail fields this test asserts on.
		char ibuf[1024];
		CHECK(CudaFormatStats(&cuda, ibuf, sizeof(ibuf)) > 0);
		CHECK(strstr(ibuf, "90") != 0);
	}

	// Stats formatter (telemetry house style)
	{
		// Sized like the production callers. The line outgrew 512 when the autopoll
		// busy-cause split was added; a short buffer truncates the transport-state
		// tail and the assertions below would fail for the wrong reason.
		char buf[1024];
		CHECK(CudaFormatStats(&cuda, buf, sizeof(buf)) > 0);
		CHECK(strstr(buf, "packets=") != 0);
		CHECK(strstr(buf, "sr_reads=") != 0);
		CHECK(strstr(buf, "state=") != 0);
		// #1126/#1128: the busy-cause split must survive formatting. Asserting it
		// here is not decoration -- adding it silently truncated the tail on a 512
		// byte buffer, which is the failure mode this line catches next time.
		CHECK(strstr(buf, "busycause=state:") != 0);
		CHECK(strstr(buf, "/in:") != 0);
		CHECK(strstr(buf, "/treq:") != 0);
		// carried review follow-up: unknown=N(last=T:CC) names the most recent
		// unknown (the bogus packet type 0x07 above was the last one).
		CHECK(cuda.cmd_unknown == 3);
		CHECK(strstr(buf, "unknown=3(last=7:00)") != 0);
		CHECK(CudaFormatStats(&cuda, buf, 0) == 0);   // zero-length guard
		// fresh device: plain unknown=0 (no last suffix)
		CudaDevice fresh;
		CudaReset(&fresh, 0, 0);
		CHECK(CudaFormatStats(&fresh, buf, sizeof(buf)) > 0);
		CHECK(strstr(buf, "unknown=0 ") != 0);
	}

	// ---- S4 timer-delayed SR-int delivery seam (CudaBindTimerDelivery) ----
	// Discipline gate: the seam is OPT-IN.  Default (unbound) = lazy CudaSettle
	// backstop, byte-identical to the pre-S4 model.  Bound = DingusPPC-style
	// schedule_sr_int: each arming edge posts a one-shot that LATER raises IFR.SR
	// via the VIA latch, independent of any guest IFR read (the M14 wall fix).
	{
		// (a) GATED-OFF (default unbound): arming an SR int schedules NOTHING;
		//     the raise is delivered only by CudaSettle on the IFR-read surface.
		CudaDevice ungated;
		CudaReset(&ungated, fake_now_mac, 0);
		CHECK(ungated.sr_schedule == 0 && ungated.sr_latch == 0);  // reset => unbound
		uint8_t f = sync_arm(&ungated);
		CHECK(f == CUDA_SEAM_NONE);                  // CV-10: raise is DEFERRED
		CHECK(ungated.sr_int_pending == 1);          // latched
		CHECK(ungated.sr_timer_arms == 0);           // NO one-shot armed (lazy-only)
		CHECK(CudaSettle(&ungated) & CUDA_SEAM_RAISE_SR_INT);  // delivered on read
		CHECK(ungated.sr_timer_fires == 0);          // timer never participated

		// (b) GATED-ON (bound): the arming edge posts a CUDA_SR_DELAY_NS one-shot;
		//     firing it raises IFR.SR through the latch WITHOUT a guest IFR read.
		g_fs = FakeSched(); g_fl = FakeLatch();
		CudaDevice bound;
		CudaReset(&bound, fake_now_mac, 0);
		CudaBindTimerDelivery(&bound, fake_schedule, &g_fs, fake_latch, &g_fl);
		sync_arm(&bound);
		CHECK(bound.sr_int_pending == 1);
		CHECK(bound.sr_timer_arms == 1);             // one-shot scheduled
		CHECK(g_fs.arms == 1 && g_fs.cb != 0);
		CHECK(g_fs.delay == CUDA_SR_DELAY_NS);        // 20us, QEMU/DingusPPC timing
		CHECK(g_fl.calls == 0);                      // NOT yet delivered (deferred)
		// Fire the one-shot: it delivers IFR.SR bit 2 through the VIA latch.
		g_fs.cb(g_fs.opaque);
		CHECK(g_fl.calls == 1 && g_fl.bits == 0x04); // IFR_SR_BIT set out-of-band
		CHECK(bound.sr_timer_fires == 1);
		CHECK(bound.sr_int_pending == 0);            // consume-once: latch cleared
		// (c) Consume-once: a second fire WITHOUT a fresh arm delivers nothing.
		g_fs.cb(g_fs.opaque);
		CHECK(g_fl.calls == 1);                      // no double delivery
		CHECK(bound.sr_timer_fires == 1);
		// (d) Mutual exclusion with the lazy surface: if CudaSettle consumed the
		//     raise first, the pending timer fire is a no-op (no double-raise).
		sync_arm(&bound);
		CHECK(bound.sr_timer_arms == 2);
		CHECK(CudaSettle(&bound) & CUDA_SEAM_RAISE_SR_INT);  // lazy read wins
		g_fs.cb(g_fs.opaque);                        // stale one-shot fires
		CHECK(g_fl.calls == 1);                      // still no extra delivery
		CHECK(bound.sr_timer_fires == 1);
	}

	// ---- S4b: 6522 shift-OUT-complete arm (CudaSRShiftOutStarted) ----
	// The ROM send routine writes SR (shift-out) then polls IFR.2 with no Cuda edge,
	// so the shift-complete int must be armed on the SR write.  Gated on the timer
	// binding (byte-identical when unbound).
	{
		CudaDevice ub; CudaReset(&ub, fake_now_mac, 0);   // UNBOUND
		CudaSRShiftOutStarted(&ub);
		CHECK(ub.sr_shift_arms == 0 && ub.sr_int_pending == 0);  // no-op: not bound

		g_fs = FakeSched(); g_fl = FakeLatch();
		CudaDevice b; CudaReset(&b, fake_now_mac, 0);
		CudaBindTimerDelivery(&b, fake_schedule, &g_fs, fake_latch, &g_fl);
		CudaSRShiftOutStarted(&b);                    // BOUND: arms the shift-complete int
		CHECK(b.sr_shift_arms == 1);
		CHECK(b.sr_int_pending == 1 && b.sr_timer_arms == 1);
		g_fs.cb(g_fs.opaque);                         // one-shot delivers IFR.SR
		CHECK(g_fl.calls == 1 && g_fl.bits == 0x04);
		CHECK(b.sr_timer_fires == 1);
	}

	// ---- S4c: reschedule-until-IER.SR (CudaBindIERReady, M14 Smoke H) ----
	// While IER.SR is DISABLED, a fired one-shot reschedules (defers) rather than
	// delivering; once enabled it delivers.  Gate the ready-fn via a settable flag.
	{
		g_fs = FakeSched(); g_fl = FakeLatch();
		static int ier_sr_on; ier_sr_on = 0;
		CudaDevice b; CudaReset(&b, fake_now_mac, 0);
		CudaBindTimerDelivery(&b, fake_schedule, &g_fs, fake_latch, &g_fl);
		CudaBindIERReady(&b, [](void *) -> int { return ier_sr_on; });
		sync_arm(&b);                                 // arm; IER.SR still off
		CHECK(b.sr_timer_arms == 1);
		g_fs.cb(g_fs.opaque);                         // fire: IER.SR off -> reschedule
		CHECK(g_fl.calls == 0);                       // NOT delivered
		CHECK(b.sr_int_pending == 1);                 // pending survives
		CHECK(b.sr_timer_reschedules == 1);
		CHECK(g_fs.arms == 2);                        // a fresh one-shot was posted
		ier_sr_on = 1;                                // guest enables IER.SR
		g_fs.cb(g_fs.opaque);                         // fire again: now delivers
		CHECK(g_fl.calls == 1 && g_fl.bits == 0x04);
		CHECK(b.sr_timer_fires == 1);
		CHECK(b.sr_int_pending == 0);                 // consumed
	}

	// ---- S4d: shift-register transport capture/commit/serve (s381) ----
	// The 9.0.1 ROM Cuda driver shifts a command OUT byte-by-byte (SR writes in
	// ACR shift-out mode), turns around by CLEARING ACR.4, then shifts the
	// response IN with TIP/TACK edges and SR latch reads. The old test popped
	// bytes on reads alone and encoded the production defect; keep every frame,
	// TREQ and completion assertion while driving the actual receive handshake.
	{
		g_fs = FakeSched(); g_fl = FakeLatch();
		CudaDevice b; CudaReset(&b, fake_now_mac, 0);
		CudaBindTimerDelivery(&b, fake_schedule, &g_fs, fake_latch, &g_fl);

		// (1) shift out a GET_TIME pseudo command [01 03] (VIA sets c->sr then
		// calls CudaSRShiftOutStarted for each byte, ACR.4 set = shift-out).
		b.sr = 0x01; CudaSRShiftOutStarted(&b);          // byte 0: packet type
		CHECK(b.sr_xfer_state == CUDA_SR_TX);
		CHECK(b.sr_transport_engaged == 1);
		b.sr = 0x03; CudaSRShiftOutStarted(&b);          // byte 1: GET_TIME cmd
		CHECK(b.in_count == 2 && b.sr_captures == 2);
		CHECK(b.treq_asserted == 0);                     // host owns the bus during TX

		// (2) turnaround: clear ACR.4 -> commit + queue the response.
		CudaACRWritten(&b, 0x00);
		CHECK(b.sr_xfer_state == CUDA_SR_RX);
		CHECK(b.packets == 1 && b.sr_commits == 1);
		CHECK(b.cmd_get_time == 1);
		CHECK(b.out_size == 7);                          // [01 00 03 t t t t]
		CHECK(b.treq_asserted == 1);                     // C2: response pending

		// (3) First read is the old latch; each qualifying edge loads one byte.
		// Extra reads cannot advance. Final-byte and end-handshake IRQs differ.
		uint8_t got[8]; int n = 0; uint8_t v;
		uint64_t arms_before_rx = b.sr_timer_arms;
		CudaSRRead(&b, &v); CHECK(v == 0x03 && b.out_pos == 0);
		uint8_t rx_orb = CUDA_TACK;
		for (int i = 0; i < 7; i++) {
			CudaORBWritten(&b, rx_orb, 0);
			CudaSRRead(&b, &v);
			got[n++] = v;
			if (i < 6) CHECK(b.treq_asserted == 1);      // more bytes coming
			uint8_t again; CudaSRRead(&b, &again); CHECK(again == v);
			rx_orb ^= CUDA_TACK;
		}
		CHECK(got[0] == CUDA_PKT_PSEUDO && got[1] == 0x00 && got[2] == 0x03);
		CHECK(b.sr_rx_bytes == 7);
		CHECK(b.treq_asserted == 0);                     // last byte read -> negated
		CHECK(b.sr_xfer_state == CUDA_SR_RX); // final latch until end handshake
		CHECK(b.sr_timer_arms == arms_before_rx + 7);
		CudaORBWritten(&b, CUDA_TIP | CUDA_TACK, 0);
		CHECK(b.sr_xfer_state == CUDA_SR_IDLE);
		CHECK(b.sr_timer_arms == arms_before_rx + 8);     // final completion included

		// (4) a follow-on command must start cleanly (TREQ negated, buffers reset).
		b.sr = 0x01; CudaSRShiftOutStarted(&b);
		b.sr = 0x16; CudaSRShiftOutStarted(&b);          // GET_AUTO_RATE
		CudaACRWritten(&b, 0x00);
		CHECK(b.packets == 2 && b.sr_commits == 2);
		CHECK(b.out_size == 4);                          // [01 00 16 rate]
		rx_orb = CUDA_TACK;
		for (int i = 0; i < 4; ++i) {
			CudaORBWritten(&b, rx_orb, 0); CudaSRRead(&b, &v);
			if (i == 0) CHECK(v == CUDA_PKT_PSEUDO);
			rx_orb ^= CUDA_TACK;
		}
		CudaORBWritten(&b, CUDA_TIP | CUDA_TACK, 0);
		CHECK(b.sr_xfer_state == CUDA_SR_IDLE && b.treq_asserted == 0);
	}

	// Active RX boundary: host end abandons unread bytes; a new autopoll
	// posted in an old tail must survive the tail read without losing byte0.
	{
		CudaDevice b; CudaReset(&b, fake_now_mac, 0);
		CudaBindTimerDelivery(&b, fake_schedule, &g_fs, fake_latch, &g_fl);
		CudaBindADB(&b, autopoll_adb_fake, 0);
		b.autopoll_on = 1; b.device_list = 1u << 3;
		g_adb_addr = 3; g_adb_present = true;
		g_adb_ret = 2; g_adb_extra_len = 2;
		g_adb_extra[0] = 0x3a; g_adb_extra[1] = 0xff;
		CudaAutopollTick(&b);
		uint8_t v;
		CudaORBWritten(&b, CUDA_TACK, 0); // first byte latched
		CudaSRRead(&b, &v); CHECK(v == 0);
		CudaORBWritten(&b, CUDA_TIP, 0); // TIP-high/TACK-low sync cannot retire RX
		CHECK(b.out_pos == 1 && b.treq_asserted && b.sr_xfer_state == CUDA_SR_RX);
		CudaORBWritten(&b, CUDA_TIP | CUDA_TACK, 0); // TACK rise alone is not TIP end
		CHECK(b.out_pos == 1 && b.treq_asserted && b.sr_xfer_state == CUDA_SR_RX);
		CudaORBWritten(&b, CUDA_TACK, 0); // next actual receive TIP fall
		CudaSRRead(&b, &v); CHECK(v == 0x40 && b.out_pos == 2);
		CudaORBWritten(&b, CUDA_TIP | CUDA_TACK, 0); // genuine TIP rise, TACK high
		CHECK(b.out_pos == 0 && b.out_size == 0 && !b.treq_asserted && b.sr_xfer_state == CUDA_SR_IDLE);
		CudaSRRead(&b, &v); CHECK(v == 0x40 && !b.rx_tail_open);
		CudaAutopollTick(&b); // fresh transaction after partial abandonment
		uint8_t tack = CUDA_TACK;
		for (int i = 0; i < 5; ++i) {
			CudaORBWritten(&b, tack, 0); CudaSRRead(&b, &v);
			tack ^= CUDA_TACK;
		}
		CHECK(v == 0xff && b.bytes_out == 7);
		CudaORBWritten(&b, CUDA_TIP | CUDA_TACK, 0);
		CHECK(b.rx_tail_open && b.sr_xfer_state == CUDA_SR_IDLE);
		CudaAutopollTick(&b); // next actual producer post, inside the old tail
		CHECK(b.autopoll_pkts == 3 && b.out_pos == 0 && b.rx_tail_posted);
		CudaSRRead(&b, &v); // old completion read cannot advance the new frame
		CHECK(v == 0xff && b.out_pos == 0 && !b.rx_tail_open);
		const uint8_t expected[5] = {0,0x40,0x3c,0x3a,0xff};
		tack = CUDA_TACK;
		for (int i = 0; i < 5; ++i) {
			CudaORBWritten(&b, tack, 0); CudaSRRead(&b, &v);
			CHECK(v == expected[i]); tack ^= CUDA_TACK;
		}
		const uint64_t arms = b.sr_timer_arms;
		CudaORBWritten(&b, tack, 0); // no phantom fourth/sixth wire byte
		CHECK(b.bytes_out == 12 && b.sr_timer_arms == arms);
		CudaORBWritten(&b, CUDA_TIP | CUDA_TACK, 0);
		CudaSRRead(&b, &v);
		CHECK(v == 0xff && b.rx_byte0_stolen == 0);
		CHECK(b.rx_tail_opens == 3 && b.rx_tail_closed_by_read == 3 && !b.rx_tail_open);
	}

	// ---- S4e: gate-OFF (unbound) transport is byte-identical (no-op seams) ----
	{
		CudaDevice ub; CudaReset(&ub, fake_now_mac, 0);   // UNBOUND (lazy-only)
		ub.sr = 0x01; CudaSRShiftOutStarted(&ub);         // no-op (no schedule)
		CudaACRWritten(&ub, 0x00);                        // no-op
		CHECK(ub.sr_xfer_state == CUDA_SR_IDLE);
		CHECK(ub.in_count == 0 && ub.packets == 0 && ub.sr_captures == 0);
		CHECK(ub.sr_transport_engaged == 0);
		uint8_t v; ub.sr = 0xAB; CudaSRRead(&ub, &v);     // plain stored-sr read
		CHECK(v == 0xAB);
	}

	// ---- #334 truthful autopoll packet delivery ----
	{
		g_fs = FakeSched(); g_fl = FakeLatch();
		CudaDevice b; CudaReset(&b, fake_now_mac, 0);
		CudaBindTimerDelivery(&b, fake_schedule, &g_fs, fake_latch, &g_fl);
		CudaSetTimerDeliveryPassive(&b, 1);
		CudaBindADB(&b, autopoll_adb_fake, 0);

		g_adb_addr = 3; g_adb_present = true;

		// (0) The classic ADB HLE owns enumeration, so its explicit machine
		// boundary synchronizes only Cuda's internal poll state. It must not
		// masquerade as either guest pseudo command or unsolicited traffic.
		const uint64_t packets0 = b.packets, responses0 = b.responses;
		const uint64_t cmd_autopoll0 = b.cmd_autopoll, cmd_acked0 = b.cmd_acked;
		CudaSyncADBFromHLE(&b, 1, (uint16_t)((1u << 2) | (1u << 3)));
		CHECK(b.autopoll_on == 1);
		CHECK(b.device_list == 0x000c);
		CHECK(b.hle_adb_syncs == 1);
		CHECK(b.packets == packets0 && b.responses == responses0);
		CHECK(b.cmd_autopoll == cmd_autopoll0 && b.cmd_acked == cmd_acked0);
		CHECK(b.out_size == 0 && b.treq_asserted == 0);
		CudaSyncADBFromHLE(&b, 0, 0);
		CHECK(b.autopoll_on == 0 && b.device_list == 0xffff);
		CHECK(b.hle_adb_syncs == 2);
		CHECK(b.out_size == 0 && b.treq_asserted == 0);

		// (a) The reference devices default autopoll OFF. Even pending data is
		// silent until the guest enables it.
		g_adb_ret = 2; g_adb_extra_len = 2;
		g_adb_extra[0] = 0x11; g_adb_extra[1] = 0x22;
		CudaAutopollTick(&b);
		CHECK(b.autopoll_pkts == 0);
		CHECK(b.autopoll_polls == 0);
		CHECK(b.out_size == 0 && b.treq_asserted == 0);
		CHECK(g_fl.calls == 0);

		// (b) Enabled autopoll with no fresh data scans the whole mask, but no
		// packet/edge is invented.
		b.autopoll_on = 1;
		g_adb_ret = 0; g_adb_extra_len = 0;
		uint64_t skips_before = b.autopoll_skips;
		CudaAutopollTick(&b);
		CHECK(b.out_size == 0);
		CHECK(b.treq_asserted == 0);
		CHECK(b.sr_xfer_state == CUDA_SR_IDLE);
		CHECK(g_fl.calls == 0);
		CHECK(b.autopoll_pkts == 0);
		CHECK(b.autopoll_skips == skips_before + 1);
		CHECK(b.autopoll_polls == 16);

		// (c) Fresh Talk-R0 data becomes [ADB, polled, command, data...].
		g_adb_ret = 2; g_adb_extra_len = 2;
		g_adb_extra[0] = 0x11; g_adb_extra[1] = 0x22;
		CudaAutopollTick(&b);
		const uint8_t expect_custom[5] = { CUDA_PKT_ADB, 0x40, 0x3C, 0x11, 0x22 };
		CHECK(b.out_size == 5);
		CHECK(memcmp(b.out_buf, expect_custom, 5) == 0);
		CHECK(b.treq_asserted == 1);
		CHECK(b.sr_xfer_state == CUDA_SR_RX);
		CHECK(g_fl.calls == 1);
		CHECK(b.autopoll_pkts == 1);

		// Full guest drain: bytes match in order, TREQ drops on the last byte,
		// state returns IDLE, and the passive binding still arms the final
		// hardware completion before leaving RX.
		uint8_t got[5];
		uint64_t autopoll_arms_before = b.sr_timer_arms;
		for (int i = 0; i < 5; i++) {
			uint8_t v;
			uint8_t f = CudaSRRead(&b, &v);
			CHECK(f & CUDA_SEAM_CLEAR_SR_INT);
			got[i] = v;
			CHECK(b.treq_asserted == (i < 4 ? 1 : 0));
		}
		CHECK(memcmp(got, expect_custom, 5) == 0);
		CHECK(b.sr_xfer_state == CUDA_SR_IDLE);
		CHECK(b.sr_timer_arms == autopoll_arms_before + 5);

		// (d) A device that returned data remains the next poll target. Restricting
		// the device list to its address proves the guest mask is honored.
		b.device_list = (uint16_t)(1u << 3);
		g_adb_ret = 0; g_adb_extra_len = 0;
		g_fl.calls = 0;
		uint64_t polls_before = b.autopoll_polls;
		CudaAutopollTick(&b);
		CHECK(b.autopoll_polls == polls_before + 1);
		CHECK(b.autopoll_pkts == 1);
		CHECK(g_fl.calls == 0);

		// (e) Absent device: nothing queued, no raise fired,
		// autopoll_skips incremented.
		g_adb_present = false;
		int out_size_before = b.out_size;
		skips_before = b.autopoll_skips;
		uint64_t pkts_before = b.autopoll_pkts;
		g_fl.calls = 0;
		CudaAutopollTick(&b);
		CHECK(b.autopoll_skips == skips_before + 1);
		CHECK(b.autopoll_pkts == pkts_before);        // no new packet
		CHECK(b.out_size == out_size_before);         // untouched
		CHECK(g_fl.calls == 0);                       // no raise fired
		g_adb_present = true;

		// (f) tick during TX (a live command shift-out in progress) -> skip;
		// in/out buffers untouched.
		{
			CudaDevice t; CudaReset(&t, fake_now_mac, 0);
			CudaBindTimerDelivery(&t, fake_schedule, &g_fs, fake_latch, &g_fl);
			CudaSetTimerDeliveryPassive(&t, 1);
			CudaBindADB(&t, autopoll_adb_fake, 0);
			t.autopoll_on = 1;
			t.sr_xfer_state = CUDA_SR_TX;
			t.in_count = 1;
			int in_count_before = t.in_count, out_size_before2 = t.out_size;
			uint64_t skips_before2 = t.autopoll_skips;
			g_fl.calls = 0;
			CudaAutopollTick(&t);
			CHECK(t.autopoll_skips == skips_before2 + 1);
			CHECK(t.in_count == in_count_before);
			CHECK(t.out_size == out_size_before2);
			CHECK(g_fl.calls == 0);
		}

		// (g) Tick with the previous packet entirely unread: no requeue and no
		// forced fresh edge. The original IFR.SR level remains the notification.
		{
			CudaDevice t; CudaReset(&t, fake_now_mac, 0);
			CudaBindTimerDelivery(&t, fake_schedule, &g_fs, fake_latch, &g_fl);
			CudaSetTimerDeliveryPassive(&t, 1);
			CudaBindADB(&t, autopoll_adb_fake, 0);
			t.autopoll_on = 1;
			g_adb_ret = 2; g_adb_extra_len = 2;
			CudaAutopollTick(&t);              // first tick: queues + delivers
			CHECK(t.autopoll_pkts == 1);
			CHECK(t.out_pos == 0);             // guest hasn't read it yet
			int out_size_before3 = t.out_size;
			uint64_t skips_before3 = t.autopoll_skips;
			g_fl.calls = 0;
			CudaAutopollTick(&t);
			CHECK(t.autopoll_pkts == 1);       // no requeue
			CHECK(t.out_size == out_size_before3);
			CHECK(t.autopoll_skips == skips_before3 + 1);
			CHECK(g_fl.calls == 0);
		}

		// (h) #2565 post-last-byte tail witness. Observation only: the bytes the
		// guest reads must be exactly what they were before the witness existed.
		{
			auto fresh = [](CudaDevice *t) {
				CudaReset(t, fake_now_mac, 0);
				CudaBindTimerDelivery(t, fake_schedule, &g_fs, fake_latch, &g_fl);
				CudaSetTimerDeliveryPassive(t, 1);
				CudaBindADB(t, autopoll_adb_fake, 0);
				t->autopoll_on = 1;
				t->device_list = (uint16_t)(1u << 3);
			};
			g_adb_addr = 3; g_adb_present = true;
			g_adb_ret = 2; g_adb_extra_len = 2;
			g_adb_extra[0] = 0x3a; g_adb_extra[1] = 0xff;
			uint8_t v = 0;

			// Paced: packet N drained, the ROM's idle tail read closes the tail,
			// then N+1 is posted. Nothing counted except liveness.
			CudaDevice t; fresh(&t);
			CudaAutopollTick(&t);
			for (int i = 0; i < 5; i++) CudaSRRead(&t, &v);
			CHECK(t.rx_tail_open == 1 && t.rx_tail_opens == 1);
			CudaSRRead(&t, &v);                        // tail read, transport idle
			CHECK(t.rx_tail_open == 0 && t.rx_tail_closed_by_read == 1);
			CudaAutopollTick(&t);
			CHECK(t.apoll_tail_checked == 2);
			CHECK(t.apoll_dequeue_in_tail == 0);
			uint8_t first = 0;
			CudaSRRead(&t, &first);
			CHECK(first == CUDA_PKT_ADB);
			CHECK(t.rx_byte0_stolen == 0);

			// Backlog: N+1 is posted inside N's tail; the next read (the ROM's
			// tail read) takes N+1's byte 0. Counted with the packet ordinal, and
			// the served byte is unchanged by the witness.
			CudaDevice u; fresh(&u);
			CudaAutopollTick(&u);
			for (int i = 0; i < 5; i++) CudaSRRead(&u, &v);
			CudaAutopollTick(&u);                      // dequeue inside the tail
			CHECK(u.apoll_tail_checked == 2);
			CHECK(u.apoll_dequeue_in_tail == 1 && u.apoll_in_tail_first_pkt[0] == 2);
			CudaSRRead(&u, &first);
			CHECK(first == CUDA_PKT_ADB);              // behaviour unchanged
			CHECK(u.rx_byte0_stolen == 1 && u.rx_byte0_stolen_first_pkt[0] == 2);
			CHECK(u.rx_tail_open == 0);
			for (int i = 1; i < 5; i++) CudaSRRead(&u, &v);
			CudaSRRead(&u, &v);                        // N+1's own tail read
			// Conservation: every opened tail ended exactly one way.
			CHECK(u.rx_tail_opens == 2);
			CHECK(u.rx_tail_opens == u.rx_tail_closed_by_read +
			      u.rx_tail_closed_by_tx + u.rx_byte0_stolen + u.rx_tail_open);
			char line[512];
			CHECK(CudaFormatTailWitness(&u, line, sizeof(line)) > 0);
			CHECK(strstr(line, "checked=2 in_tail=1 stolen=1 opens=2 "
			                   "closed=read:1/tx:0 open=0 in_tail_pkts=2 "
			                   "stolen_pkts=2") != NULL);

			// A command send closes an open tail and forgets the queued packet.
			// Only an ACTIVE timer binding models shift-out (a passive one keeps
			// solicited traffic on the lazy path, so its tails close by read).
			CudaDevice w; fresh(&w);
			CudaSetTimerDeliveryPassive(&w, 0);
			CudaAutopollTick(&w);
			uint8_t active_orb = CUDA_TACK;
			for (int i = 0; i < 5; i++) {
				CudaORBWritten(&w, active_orb, 0); CudaSRRead(&w, &v);
				active_orb ^= CUDA_TACK;
			}
			CudaORBWritten(&w, CUDA_TIP | CUDA_TACK, 0);
			CHECK(w.rx_tail_open == 1);
			w.sr = 0x01;
			CudaSRShiftOutStarted(&w);
			CHECK(w.rx_tail_open == 0 && w.rx_tail_closed_by_tx == 1);
			CHECK(CudaFormatTailWitness(&w, line, sizeof(line)) > 0);
			CHECK(strstr(line, "in_tail_pkts=- stolen_pkts=-") != NULL);
		}

		// (i) #2565 retire gate. The bridge's per-tick protocol, driven by hand:
		// decide from "previous post outstanding", gated tick, after(), note_post on
		// a post, note_retired when the guest retires. The guest is modelled as the
		// v02.28 receive transaction: 5 RX byte reads, one idle tail SR read
		// (0x500092c6), then retirement.
		{
			struct Rig {
				CudaDevice d;
				ADBRetireGate g;
				bool outstanding;
				std::vector<uint8_t> got;     // keycodes the "ISR" parsed at buffer[3]
				uint64_t steals_seen;         // frames whose first byte was not CUDA_PKT_ADB
			};
			auto rig_init = [](Rig *r, bool enabled, unsigned bound) {
				CudaReset(&r->d, fake_now_mac, 0);
				CudaBindTimerDelivery(&r->d, fake_schedule, &g_fs, fake_latch, &g_fl);
				CudaSetTimerDeliveryPassive(&r->d, 1);
				CudaBindADB(&r->d, keyq_adb_fake, 0);
				r->d.autopoll_on = 1;
				r->d.device_list = (uint16_t)(1u << 2);
				adb_retire_gate_init(&r->g, enabled, bound);
				r->outstanding = false;
				r->got.clear();
				r->steals_seen = 0;
			};
			// One bridge poll tick. Returns the gate decision.
			auto tick = [](Rig *r) {
				const int dec = adb_retire_gate_decide(&r->g, r->outstanding);
				const uint64_t before = r->d.autopoll_pkts;
				const bool deferred =
				    CudaAutopollTickGated(&r->d, dec == ADB_RETIRE_GATE_HOLD) != 0;
				adb_retire_gate_after(&r->g, deferred, !g_keyq.empty());
				if (r->d.autopoll_pkts != before) {
					adb_retire_gate_note_post(&r->g);
					r->outstanding = true;
				}
				return dec;
			};
			auto drain = [](Rig *r) {               // the ISR's 5 byte reads
				uint8_t b[5] = {0};
				for (int i = 0; i < 5; i++) CudaSRRead(&r->d, &b[i]);
				if (b[0] != CUDA_PKT_ADB) r->steals_seen++;
				r->got.push_back(b[0] == CUDA_PKT_ADB ? b[3] : b[2]);
			};
			auto tail_read = [](Rig *r) { uint8_t v; CudaSRRead(&r->d, &v); };
			auto retire = [](Rig *r) {
				r->outstanding = false;
				adb_retire_gate_note_retired(&r->g);
			};

			// Deferral inside the tail; order preserved; nothing lost or stolen.
			Rig r;
			rig_init(&r, true, 4);
			g_keyq = {0x24, 0xa4, 0x3a, 0xba};   // Return down/up, Option down/up
			CHECK(tick(&r) == ADB_RETIRE_GATE_PASS);       // unarmed: plain post
			drain(&r); tail_read(&r); retire(&r);          // first retirement arms it
			CHECK(r.g.armed == 1);
			CHECK(tick(&r) == ADB_RETIRE_GATE_PASS);       // posts Return-up
			drain(&r);                                     // tail now open
			CHECK(r.d.rx_tail_open == 1);
			const size_t q_before = g_keyq.size();
			const int talks_before = g_keyq_talks;
			CHECK(tick(&r) == ADB_RETIRE_GATE_HOLD);       // backlog tick in the tail
			CHECK(g_keyq.size() == q_before);              // nothing dequeued
			CHECK(g_keyq_talks == talks_before);           // adb_fn not even called
			CHECK(r.d.apoll_retire_deferred == 1 && r.g.deferred == 1);
			CHECK(r.g.deferred_pending == 1);
			CHECK(r.d.apoll_dequeue_in_tail == 0);
			tail_read(&r);                                 // tail closes by read
			CHECK(r.d.rx_tail_open == 0 && r.d.rx_byte0_stolen == 0);
			CHECK(tick(&r) == ADB_RETIRE_GATE_HOLD);       // L3 window: still unretired
			CHECK(r.g.deferred == 2 && r.g.streak == 2);
			retire(&r);
			CHECK(r.g.streak == 0);
			while (!g_keyq.empty()) {
				CHECK(tick(&r) == ADB_RETIRE_GATE_PASS);
				drain(&r); tail_read(&r); retire(&r);
			}
			const uint8_t want[] = {0x24, 0xa4, 0x3a, 0xba};
			CHECK(r.got.size() == 4);
			for (int i = 0; i < 4; i++) CHECK(r.got[(size_t)i] == want[i]);
			CHECK(r.steals_seen == 0 && r.d.rx_byte0_stolen == 0);
			CHECK(r.d.apoll_dequeue_in_tail == 0);
			CHECK(r.g.timeouts == 0 && r.g.max_streak == 2);
			char line[512];
			CHECK(CudaFormatTailWitness(&r.d, line, sizeof(line)) > 0);
			CHECK(strstr(line, "in_tail=0 stolen=0 ") != NULL);
			CHECK(strstr(line, " deferred=2") != NULL);

			// A hold on a BUSY transport is the ordinary busy skip: not a deferral,
			// does not advance the bound.
			rig_init(&r, true, 4);
			g_keyq = {0x00, 0x80};
			tick(&r); drain(&r); tail_read(&r); retire(&r);
			tick(&r);                                      // posted, unread: busy
			const uint64_t busy_before = r.d.autopoll_skip_busy;
			CHECK(tick(&r) == ADB_RETIRE_GATE_HOLD);
			CHECK(r.d.autopoll_skip_busy == busy_before + 1);
			CHECK(r.d.apoll_retire_deferred == 0 && r.g.deferred == 0 && r.g.streak == 0);

			// Bounded escape: a retirement that never comes releases after `bound`
			// idle holds, counted, so input slows visibly but never stops.
			rig_init(&r, true, 3);
			g_keyq = {0x37, 0xb7, 0x00};                   // Command down/up, 'a'
			tick(&r); drain(&r); tail_read(&r); retire(&r);
			tick(&r); drain(&r); tail_read(&r);            // Command-up never retired
			CHECK(tick(&r) == ADB_RETIRE_GATE_HOLD);
			CHECK(tick(&r) == ADB_RETIRE_GATE_HOLD);
			CHECK(tick(&r) == ADB_RETIRE_GATE_HOLD);
			CHECK(r.g.streak == 3 && g_keyq.size() == 1);
			CHECK(tick(&r) == ADB_RETIRE_GATE_RELEASE);    // posts 'a' anyway
			CHECK(r.g.timeouts == 1 && g_keyq.empty());
			CHECK(r.g.streak == 0 && r.g.max_streak == 3);
			drain(&r);
			CHECK(r.got.size() == 3 && r.got[2] == 0x00);  // delivered, in order

			// Unarmed or disabled: fails open (pre-gate behaviour), which also
			// reproduces the #2565 steal as the negative control for the gate.
			for (int enabled = 0; enabled < 2; enabled++) {
				rig_init(&r, enabled != 0, 4);
				g_keyq = {0x24, 0xa4};
				if (!enabled) { r.g.armed = 1; }       // disabled beats armed
				CHECK(tick(&r) == ADB_RETIRE_GATE_PASS);
				drain(&r);                             // tail open, Return-up queued
				CHECK(tick(&r) == ADB_RETIRE_GATE_PASS);
				CHECK(r.d.apoll_dequeue_in_tail == 1);
				tail_read(&r);                         // the ROM's tail read steals byte 0
				CHECK(r.d.rx_byte0_stolen == 1);
				drain(&r);                             // ISR sees the shifted frame
				CHECK(r.steals_seen == 1);
				CHECK(r.d.apoll_retire_deferred == 0 && r.g.deferred == 0);
			}
			g_keyq.clear();
		}
	}

	// ---- #2959 scope: the deferred announcement is active-edge-RX only ----
	// Passive (read-driven) delivery keeps its immediate latch inside a tail: its
	// hazard is the byte-0 pop that the #2565 retire gate owns, and that pop
	// re-arms the announcement itself. (The active case is driven against the
	// real VIA in test_dev_via6522.cpp test_first_pair_tail.)
	{
		g_fs = FakeSched(); g_fl = FakeLatch();
		CudaDevice p; CudaReset(&p, fake_now_mac, 0);
		CudaBindTimerDelivery(&p, fake_schedule, &g_fs, fake_latch, &g_fl);
		CudaSetTimerDeliveryPassive(&p, 1);
		CudaBindADB(&p, autopoll_adb_fake, 0);
		p.autopoll_on = 1; p.device_list = (uint16_t)(1u << 3);
		g_adb_addr = 3; g_adb_present = true;
		g_adb_ret = 2; g_adb_extra_len = 2;
		g_adb_extra[0] = 0x3a; g_adb_extra[1] = 0xff;
		uint8_t v;
		CudaAutopollTick(&p);
		for (int i = 0; i < 5; i++) CudaSRRead(&p, &v);
		CHECK(p.rx_tail_open == 1);
		g_fl.calls = 0;
		CudaAutopollTick(&p);                          // in-tail post, passive
		CHECK(p.apoll_dequeue_in_tail == 1 && g_fl.calls == 1);
		CHECK(p.rx_attn_deferred == 0 && p.rx_attn_deferrals == 0);
	}

	// ---- #336: native system-control notification seam ----
	// The callback is an observer/action adapter on valid Cuda commands only;
	// packet framing and existing counters remain device-owned.
	{
		SystemControlProbe first = { 0, 0 };
		SystemControlProbe second = { 0, 0 };

		CudaReset(&cuda, fake_now_mac, 0);
		host_orb = 0x38;
		host_acr = 0x00;

		// Default-unbound is safe and retains the historical ACK/counter path.
		std::vector<uint8_t> r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_POWERDOWN });
		CHECK(r.size() == 3 && r[0] == CUDA_PKT_PSEUDO && r[1] == 0 &&
		      r[2] == CUDA_CMD_POWERDOWN);
		CHECK(cuda.powerdowns_latched == 1);
		CHECK(first.calls == 0 && second.calls == 0);

		CudaBindSystemControl(&cuda, mock_system_control, &first);
		// Malformed system-control requests neither increment the command counter
		// nor notify the host.
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_POWERDOWN, 0x00 });
		CHECK(r.size() == 4 && r[0] == CUDA_PKT_ERROR &&
		      r[1] == CUDA_ERR_BAD_ARGS && r[2] == CUDA_PKT_PSEUDO &&
		      r[3] == CUDA_CMD_POWERDOWN);
		CHECK(cuda.cmd_bad_param == 1);
		CHECK(cuda.powerdowns_latched == 1);
		CHECK(first.calls == 0);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_RESET_SYSTEM, 0x00 });
		CHECK(r.size() == 4 && r[0] == CUDA_PKT_ERROR &&
		      r[1] == CUDA_ERR_BAD_ARGS && r[2] == CUDA_PKT_PSEUDO &&
		      r[3] == CUDA_CMD_RESET_SYSTEM);
		CHECK(cuda.cmd_bad_param == 2);
		CHECK(cuda.resets_latched == 0);
		CHECK(first.calls == 0);

		// Each valid command notifies exactly once, after preserving its ACK and
		// telemetry contract. The generalized seam also carries RESET_SYSTEM.
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_POWERDOWN });
		CHECK(r.size() == 3 && r[1] == 0 && r[2] == CUDA_CMD_POWERDOWN);
		CHECK(cuda.powerdowns_latched == 2);
		CHECK(first.calls == 1 && first.last_command == CUDA_CMD_POWERDOWN);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_RESET_SYSTEM });
		CHECK(r.size() == 3 && r[1] == 0 && r[2] == CUDA_CMD_RESET_SYSTEM);
		CHECK(cuda.resets_latched == 1);
		CHECK(first.calls == 2 && first.last_command == CUDA_CMD_RESET_SYSTEM);

		// Rebinding redirects subsequent notifications; explicit unbinding is safe.
		CudaBindSystemControl(&cuda, mock_system_control, &second);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_POWERDOWN });
		CHECK(r.size() == 3 && r[1] == 0);
		CHECK(first.calls == 2);
		CHECK(second.calls == 1 && second.last_command == CUDA_CMD_POWERDOWN);
		CudaBindSystemControl(&cuda, 0, 0);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_RESET_SYSTEM });
		CHECK(r.size() == 3 && r[1] == 0);
		CHECK(second.calls == 1);

		// Reset clears injected services and counters. A post-reset valid command
		// remains safe; explicitly rebinding restores delivery.
		CudaBindSystemControl(&cuda, mock_system_control, &first);
		CudaReset(&cuda, fake_now_mac, 0);
		host_orb = 0x38;
		host_acr = 0x00;
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_POWERDOWN });
		CHECK(r.size() == 3 && r[1] == 0);
		CHECK(cuda.powerdowns_latched == 1 && cuda.resets_latched == 0);
		CHECK(first.calls == 2);                    // reset removed first binding
		CudaBindSystemControl(&cuda, mock_system_control, &second);
		r = roundtrip({ CUDA_PKT_PSEUDO, CUDA_CMD_RESET_SYSTEM });
		CHECK(r.size() == 3 && r[1] == 0);
		CHECK(cuda.resets_latched == 1);
		CHECK(second.calls == 2 && second.last_command == CUDA_CMD_RESET_SYSTEM);
	}

	printf("RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
