#include "dev_awacs.h"
#include "audio_awacs_dispatch.h"
#include "dev_dbdma.h"
#include "device_state_codec.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <vector>

static uint32_t bswap32(uint32_t v)
{
	return __builtin_bswap32(v);
}

static void put_le16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

static void put_be16(uint8_t *p, int16_t v)
{
	const uint16_t u = (uint16_t)v;
	p[0] = (uint8_t)(u >> 8);
	p[1] = (uint8_t)u;
}

struct MockGuestMem {
	uint8_t ram[131072];
};

static int mock_mem_rw(void *opaque, uint32_t addr, void *buf, size_t len, int write)
{
	MockGuestMem *m = (MockGuestMem *)opaque;
	if (addr >= sizeof(m->ram) || len > sizeof(m->ram) - addr)
		return -1;
	if (write)
		memcpy(m->ram + addr, buf, len);
	else
		memcpy(buf, m->ram + addr, len);
	return 0;
}

struct MockHostSink {
	std::vector<int16_t> pcm;
	int queued_ms_override = -1;
	int queued_ms_per_push = 0;
	int cur_queued_ms = 0;
	int last_rate_hz = 0;
	unsigned pushes = 0;
	unsigned clears = 0;
};

static void mock_push_pcm(void *opaque, const int16_t *samples, size_t frames, int rate_hz)
{
	MockHostSink *s = (MockHostSink *)opaque;
	s->pushes++;
	s->last_rate_hz = rate_hz;
	s->pcm.insert(s->pcm.end(), samples, samples + frames * 2u);
	if (s->queued_ms_override >= 0)
		s->cur_queued_ms += s->queued_ms_per_push;
}

static int mock_queued_ms(void *opaque)
{
	MockHostSink *s = (MockHostSink *)opaque;
	if (s->queued_ms_override < 0)
		return -1;
	return s->cur_queued_ms;
}

static void mock_clear_stream(void *opaque)
{
	MockHostSink *s = (MockHostSink *)opaque;
	s->clears++;
	s->cur_queued_ms = 0;
}

static unsigned g_tx_irqs = 0;
static void count_tx_irq(void *) { g_tx_irqs++; }

static unsigned g_rx_irqs = 0;
static void count_rx_irq(void *) { g_rx_irqs++; }

static unsigned g_codec_irq_edges = 0;
static bool g_codec_irq_level = false;
static void on_codec_irq(void *, bool asserted)
{
	g_codec_irq_edges++;
	g_codec_irq_level = asserted;
}

static void put_dbdma_desc(MockGuestMem *m, uint32_t at, uint16_t req, uint16_t cmd,
                           uint32_t addr, uint32_t dep)
{
	memset(m->ram + at, 0, 16);
	put_le16(m->ram + at + 0, req);
	put_le16(m->ram + at + 2, cmd);
	put_le32(m->ram + at + 4, addr);
	put_le32(m->ram + at + 8, dep);
}

static void test_registers_and_attenuation()
{
	AwacsDevice awacs;
	DevAwacsReset(&awacs, AWACS_CORE99_BASE);
	DevAwacsBindIRQ(&awacs, on_codec_irq, nullptr);

	// Initial state: muted speaker, 44100 Hz, Screamer revision 3 / Crystal mfg 1.
	assert(DevAwacsSampleRateHz(&awacs) == 44100);
	assert(DevAwacsOutputMuted(&awacs));
	const uint32_t stat = bswap32((uint32_t)DevAwacsRead(&awacs, AWACS_CORE99_BASE + AWACS_REG_CODEC_STAT, 4));
	const AudioAwacsCodecStatus decoded = audio_awacs_decode_codec_status(stat);
	assert(decoded.codec_ready);
	assert(decoded.revision == AUDIO_AWACS_REVISION_SCREAMER);
	assert(decoded.manufacturer == 1u);

	// Test sample-rate table indices 0..7 in little-endian SOUND_CTRL.
	const int expected_rates[8] = {44100, 29400, 22050, 17640, 14700, 11025, 8820, 7350};
	for (uint32_t idx = 0; idx < 8; ++idx) {
		DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_SOUND_CTRL, 4,
		              bswap32(idx << AWACS_SOUND_CTRL_RATE_SHIFT));
		assert(DevAwacsSampleRateHz(&awacs) == expected_rates[idx]);
		const uint32_t readback =
			bswap32((uint32_t)DevAwacsRead(&awacs, AWACS_CORE99_BASE + AWACS_REG_SOUND_CTRL, 4));
		assert(((readback >> AWACS_SOUND_CTRL_RATE_SHIFT) & 7u) == idx);
	}

	// Write CODEC_CTRL with NEWECMD busy bit set; readback must clear busy bit and update shadow reg.
	const uint32_t write_reg4 = AWACS_CODEC_CTRL_NEWECMD | (4u << 12) | ((2u << 6) | 0u); // L=-3dB, R=0dB
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_CODEC_CTRL, 4, bswap32(write_reg4));
	const uint32_t ctrl_rb =
		bswap32((uint32_t)DevAwacsRead(&awacs, AWACS_CORE99_BASE + AWACS_REG_CODEC_CTRL, 4));
	assert((ctrl_rb & AWACS_CODEC_CTRL_NEWECMD) == 0);
	assert(awacs.codec_regs[4] == ((2u << 6) | 0u));

	// Reg 7 readback exposes shadow reg 4 in CODEC_STAT bits [15:4].
	const uint32_t reg7_cmd = (7u << 12) | audio_awacs_encode_reg7_readback(4, true);
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_CODEC_CTRL, 4, bswap32(reg7_cmd));
	const uint32_t stat_rb = bswap32((uint32_t)DevAwacsRead(&awacs, AWACS_CORE99_BASE + AWACS_REG_CODEC_STAT, 4));
	assert((stat_rb & AUDIO_AWACS_STATUS_CODEC_READY) != 0);
	assert(((stat_rb >> AUDIO_AWACS_STATUS_READBACK_SHIFT) & 0x0fffu) == awacs.codec_regs[4]);

	// Headphone mute alone (speaker unmuted) must keep internal speaker audible.
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_CODEC_CTRL, 4,
	              bswap32((1u << 12) | AUDIO_AWACS_REGISTER_1_HEADPHONE_MUTE));
	assert(!DevAwacsOutputMuted(&awacs));
}

static void test_tx_ring_pacing_byteswap_and_stop_clear()
{
	AwacsDevice awacs;
	DbdmaChannel tx, rx;
	MockGuestMem mem = {};
	MockHostSink sink;
	sink.queued_ms_override = 0;
	sink.queued_ms_per_push = 25; // 2 descriptors => 50ms >= 45ms watermark
	g_tx_irqs = 0;
	g_rx_irqs = 0;

	DevAwacsReset(&awacs, AWACS_CORE99_BASE);
	DbdmaReset(&tx, DBDMA_AWACS_TX_CORE99_BASE);
	DbdmaReset(&rx, DBDMA_AWACS_RX_CORE99_BASE);

	AwacsHostSink hs = {mock_push_pcm, mock_queued_ms, mock_clear_stream, &sink};
	DevAwacsBindHostSink(&awacs, &hs);
	DbdmaBindMemory(&tx, mock_mem_rw, &mem);
	DbdmaBindTransfer(&tx, DevAwacsTxTransfer, &awacs);
	DbdmaBindIRQ(&tx, count_tx_irq, nullptr);
	DbdmaBindMemory(&rx, mock_mem_rw, &mem);
	DbdmaBindTransfer(&rx, DevAwacsRxTransfer, &awacs);
	DbdmaBindIRQ(&rx, count_rx_irq, nullptr);

	// Configure 44100 Hz, unmute speaker, R=-3dB (step 2 -> 23198/32768), L=0dB.
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_SOUND_CTRL, 4, 0u);
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_CODEC_CTRL, 4, bswap32((1u << 12) | 0u));
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_CODEC_CTRL, 4, bswap32((4u << 12) | 2u));

	// Build a 2-descriptor infinite ring at offset 0x0100 -> 0x0110 -> branches back to 0x0100.
	// Buffers at 0x1000 and 0x2000 (4096 bytes each = 1024 stereo frames).
	for (uint32_t f = 0; f < 1024; ++f) {
		put_be16(mem.ram + 0x1000u + f * 4u + 0u, 10000);
		put_be16(mem.ram + 0x1000u + f * 4u + 2u, 20000);
		put_le16(mem.ram + 0x2000u + f * 4u + 0u, (uint16_t)(int16_t)-10000);
		put_le16(mem.ram + 0x2000u + f * 4u + 2u, (uint16_t)(int16_t)-20000);
	}
	const uint16_t cmd_next = DBDMA_CMD_OUTPUT_LAST | (DBDMA_COND_ALWAYS << 4);
	const uint16_t cmd_loop = DBDMA_CMD_OUTPUT_LAST | (DBDMA_COND_ALWAYS << 4) | (DBDMA_COND_ALWAYS << 2);
	put_dbdma_desc(&mem, 0x0100u, 4096, cmd_next, 0x1000u, 0);
	put_dbdma_desc(&mem, 0x0110u, 4096, cmd_loop, 0x2000u, 0x0100u);

	DbdmaWrite(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_CMDPTR_LO, 4, bswap32(0x0100u));
	// Start TX DBDMA: 1024-byte initial credit allows 1x 4096-byte descriptor
	// (deficit -> -3072 B) and then pauses via NOT_READY!
	DbdmaWrite(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_CONTROL, 4,
	           bswap32(((uint32_t)DBDMA_RUN << 16) | DBDMA_RUN));

	const uint32_t st1 = bswap32((uint32_t)DbdmaRead(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_STATUS, 4));
	assert((st1 & DBDMA_DEAD) == 0);
	assert((st1 & (DBDMA_RUN | DBDMA_ACTIVE)) == (DBDMA_RUN | DBDMA_ACTIVE));
	assert(awacs.tx_descriptors == 1u);
	assert(awacs.tx_throttled == 1u);
	assert(g_tx_irqs == 1u);
	assert(sink.last_rate_hz == 44100);
	// Frame 0 BE scaling: L=10000 * 32768 >> 15 = 10000, R=20000 * 23198 >> 15 = 14158.
	assert(sink.pcm[0] == 10000);
	assert(sink.pcm[1] == 14158);

	// Verify frame_count (+0x50) advanced by 1024 frames, then resets via STORE_WORD / MMIO.
	assert(bswap32((uint32_t)DevAwacsRead(&awacs, AWACS_CORE99_BASE + AWACS_REG_FRAME_COUNT, 4)) == 1024u);
	assert(awacs.unsupported == 0);
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_FRAME_COUNT, 4, bswap32(0x12345678u));
	assert(bswap32((uint32_t)DevAwacsRead(&awacs, AWACS_CORE99_BASE + AWACS_REG_FRAME_COUNT, 4)) == 0x12345678u);

	// Repay -3072 B deficit over 5 ms ticks (882 B/tick -> 4 ticks brings credit to +456 B)
	// and verify byteswap=1 on descriptor 2!
	sink.cur_queued_ms = 10;
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_BYTESWAP, 4, bswap32(1u));
	for (int t = 0; t < 4; ++t)
		DevAwacsServiceTx(&awacs, &tx, &rx, 5u);
	assert(awacs.tx_descriptors == 2u);
	assert(g_tx_irqs == 2u);
	const size_t desc2_start = 1u * 1024u * 2u;
	assert(sink.pcm[desc2_start + 0] == -10000);
	assert(sink.pcm[desc2_start + 1] == -14159 || sink.pcm[desc2_start + 1] == -14158);

	// Verify host watermark (120 ms) still throttles even when DAC credit is positive!
	sink.cur_queued_ms = (int)AWACS_TX_WATERMARK_MS;
	const uint64_t desc_before_wm = awacs.tx_descriptors;
	for (int t = 0; t < 10; ++t)
		DevAwacsServiceTx(&awacs, &tx, &rx, 5u);
	assert(awacs.tx_descriptors == desc_before_wm);
	sink.cur_queued_ms = 10;

	// RX DBDMA channel paced cleanly.
	put_dbdma_desc(&mem, 0x0300u, 512, DBDMA_CMD_INPUT_LAST | (DBDMA_COND_ALWAYS << 2), 0x3000u, 0x0300u);
	memset(mem.ram + 0x3000u, 0x55, 512);
	DbdmaWrite(&rx, DBDMA_AWACS_RX_CORE99_BASE + DBDMA_REG_CMDPTR_LO, 4, bswap32(0x0300u));
	DbdmaWrite(&rx, DBDMA_AWACS_RX_CORE99_BASE + DBDMA_REG_CONTROL, 4,
	           bswap32(((uint32_t)DBDMA_RUN << 16) | DBDMA_RUN));
	assert(awacs.rx_descriptors == 1u);
	assert(mem.ram[0x3000u] == 0);

	// Stop TX DBDMA: RUN=0 clears ACTIVE synchronously, preserves host audio & budget.
	const int64_t budget_before_stop = awacs.tx_byte_budget;
	DbdmaWrite(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_CONTROL, 4, bswap32((uint32_t)DBDMA_RUN << 16));
	DevAwacsOnTxStopped(&awacs);
	const uint32_t st_stop = bswap32((uint32_t)DbdmaRead(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_STATUS, 4));
	assert((st_stop & (DBDMA_RUN | DBDMA_ACTIVE | DBDMA_DEAD)) == 0);
	assert(sink.clears == 0u);
	assert(awacs.tx_byte_budget == budget_before_stop);
}

static void test_nosound_pacing_and_savestate()
{
	AwacsDevice awacs;
	DbdmaChannel tx;
	MockGuestMem mem = {};
	MockHostSink sink;
	sink.queued_ms_override = -1; // Simulate nosound / unopened host stream.
	g_tx_irqs = 0;

	DevAwacsReset(&awacs, AWACS_CORE99_BASE);
	DbdmaReset(&tx, DBDMA_AWACS_TX_CORE99_BASE);
	AwacsHostSink hs = {mock_push_pcm, mock_queued_ms, mock_clear_stream, &sink};
	DevAwacsBindHostSink(&awacs, &hs);
	DbdmaBindMemory(&tx, mock_mem_rw, &mem);
	DbdmaBindTransfer(&tx, DevAwacsTxTransfer, &awacs);
	DbdmaBindIRQ(&tx, count_tx_irq, nullptr);

	const uint16_t cmd_loop = DBDMA_CMD_OUTPUT_LAST | (DBDMA_COND_ALWAYS << 4) | (DBDMA_COND_ALWAYS << 2);
	put_dbdma_desc(&mem, 0x0100u, 4096, cmd_loop, 0x1000u, 0x0100u);
	DbdmaWrite(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_CMDPTR_LO, 4, bswap32(0x0100u));
	DbdmaWrite(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_CONTROL, 4,
	           bswap32(((uint32_t)DBDMA_RUN << 16) | DBDMA_RUN));
	// Initial credit 1024 allows 1x 4096 descriptor (deficit -3072), then pauses via NOT_READY.
	assert(awacs.tx_descriptors == 1u);
	assert(g_tx_irqs == 1u);

	// 4 ticks * 5ms = 20ms (~3528 bytes at 44.1k stereo) repays -3072 and unlocks 2nd descriptor.
	for (int i = 0; i < 4; ++i)
		DevAwacsServiceTx(&awacs, &tx, nullptr, 5u);
	assert(awacs.tx_descriptors == 2u);
	assert(g_tx_irqs == 2u);

	// 65,536-byte descriptor (reqCount == 0) must still complete in nosound without permanent stall!
	put_dbdma_desc(&mem, 0x0200u, 0u, DBDMA_CMD_OUTPUT_LAST | (DBDMA_COND_ALWAYS << 4), 0x1000u, 0u);
	put_dbdma_desc(&mem, 0x0210u, 0u, DBDMA_CMD_STOP, 0u, 0u);
	DbdmaWrite(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_CONTROL, 4, bswap32((uint32_t)DBDMA_RUN << 16));
	// Advance until tx_byte_budget > 0 (takes <= 36 ms to repay -3636 B).
	for (int i = 0; i < 10; ++i)
		DevAwacsServiceTx(&awacs, nullptr, nullptr, 5u);
	assert(awacs.tx_byte_budget > 0);
	DbdmaWrite(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_CMDPTR_LO, 4, bswap32(0x0200u));
	DbdmaWrite(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_CONTROL, 4,
	           bswap32(((uint32_t)DBDMA_RUN << 16) | DBDMA_RUN));
	assert(awacs.tx_descriptors == 3u);
	assert(awacs.tx_bytes == 2u * 4096u + 65536u);
	const uint32_t st_done64 = bswap32((uint32_t)DbdmaRead(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_STATUS, 4));
	assert((st_done64 & DBDMA_ACTIVE) == 0);

	// 24-descriptor / 4,096-byte CD-boot chain ending in STOP must NOT race to STOP in 0 ms!
	DevAwacsReset(&awacs, AWACS_CORE99_BASE);
	DevAwacsBindHostSink(&awacs, &hs);
	DbdmaReset(&tx, DBDMA_AWACS_TX_CORE99_BASE);
	DbdmaBindMemory(&tx, mock_mem_rw, &mem);
	DbdmaBindTransfer(&tx, DevAwacsTxTransfer, &awacs);
	DbdmaBindIRQ(&tx, count_tx_irq, nullptr);
	for (uint32_t i = 0; i < 24u; ++i) {
		put_dbdma_desc(&mem, 0x0400u + i * 16u, 4096u,
		               DBDMA_CMD_OUTPUT_LAST | (DBDMA_COND_ALWAYS << 4), 0x1000u, 0u);
	}
	put_dbdma_desc(&mem, 0x0400u + 24u * 16u, 0u, DBDMA_CMD_STOP, 0u, 0u);
	DbdmaWrite(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_CMDPTR_LO, 4, bswap32(0x0400u));
	DbdmaWrite(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_CONTROL, 4,
	           bswap32(((uint32_t)DBDMA_RUN << 16) | DBDMA_RUN));
	// After 0 ms, only desc 0 ran; channel stays ACTIVE (does NOT hit STOP or re-trigger ISR storm).
	assert(awacs.tx_descriptors == 1u);
	const uint32_t st_chain = bswap32((uint32_t)DbdmaRead(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_STATUS, 4));
	assert((st_chain & (DBDMA_RUN | DBDMA_ACTIVE)) == (DBDMA_RUN | DBDMA_ACTIVE));
	// Tick ~580 ms -> all 24 descriptors drain and reach STOP cleanly!
	for (int i = 0; i < 120; ++i)
		DevAwacsServiceTx(&awacs, &tx, nullptr, 5u);
	assert(awacs.tx_descriptors == 24u);
	const uint32_t st_chain_end = bswap32((uint32_t)DbdmaRead(&tx, DBDMA_AWACS_TX_CORE99_BASE + DBDMA_REG_STATUS, 4));
	assert((st_chain_end & DBDMA_ACTIVE) == 0);

	// SaveState / LoadState round-trip.
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_BYTESWAP, 4, bswap32(1u));
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_FRAME_COUNT, 4, bswap32(0xCAFE0042u));
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_SOUND_CTRL, 4, bswap32(2u << 8)); // 22050 Hz
	DevAwacsWrite(&awacs, AWACS_CORE99_BASE + AWACS_REG_CODEC_CTRL, 4, bswap32((4u << 12) | 0x0041u));

	DeviceStateWriter w;
	assert(awacs.SaveState(w));

	AwacsDevice restored;
	DevAwacsReset(&restored, AWACS_CORE99_BASE);
	DeviceStateReader r(w.Bytes(), w.Size());
	assert(restored.LoadState(r));
	assert(restored.byteswap == 1u);
	assert(restored.frame_count == 0xCAFE0042u);
	assert(DevAwacsSampleRateHz(&restored) == 22050);
	assert(restored.codec_regs[4] == 0x0041u);
}

int main()
{
	test_registers_and_attenuation();
	test_tx_ring_pacing_byteswap_and_stop_clear();
	test_nosound_pacing_and_savestate();
	printf("test_dev_awacs: PASS\n");
	return 0;
}
