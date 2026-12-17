/*
 *  dev_awacs.cpp - Apple Screamer/AWACS audio codec & KeyLargo DBDMA interface.
 *
 *  Clean-room behavioral reimplementation from Apple hardware behavior
 *  documented in Linux `sound/ppc/awacs.h` + `sound/ppc/awacs.c` (GPL-2.0-or-later),
 *  MAME `awacs_macrisc.cpp` (BSD-3-Clause), and `mcayland/openbios`
 *  `drivers/macio.c` (GPL-2.0). No external source code is copied.
 */

#include "dev_awacs.h"
#include "audio_awacs_dispatch.h"
#include "dev_dbdma.h"
#include "device_state_codec.h"

#include <stdio.h>
#include <string.h>

// KeyLargo Screamer crystal sample-rate table indexed by SOUND_CTRL[10:8].
static const int kAwacsSampleRates[8] = {
	44100, 29400, 22050, 17640, 14700, 11025, 8820, 7350
};

// -1.5 dB/step linear amplitude scale in Q15 (0 = 0 dB -> 32768; 15 = -22.5 dB -> 2456).
static const int32_t kAwacsAttenQ15[16] = {
	32768, 27571, 23198, 19519, 16423, 13819, 11627, 9783,
	8232,  6926,  5828,  4904,  4126,  3472,  2921,  2458
};

static constexpr size_t kAwacsScratchFrames = 2048u;
static constexpr uint32_t kAwacsStateTag = 0x43415741u; // "AWAC"
static constexpr uint16_t kAwacsStateVersion = 2u;
static constexpr uint16_t kAwacsStateVersionLegacy = 1u;

static inline uint32_t awacs_bswap32(uint32_t v)
{
	return __builtin_bswap32(v);
}

static void awacs_warn(AwacsDevice *d, const char *what)
{
	d->unsupported++;
	if (!d->warn_what)
		d->warn_what = what;
}

static void awacs_update_irq(AwacsDevice *d)
{
	const bool port_irq = (d->sound_ctrl & AWACS_SOUND_CTRL_PORTCHG) != 0 &&
	                      (d->sound_ctrl & AWACS_SOUND_CTRL_IEPC) != 0;
	const bool err_irq = (d->sound_ctrl & AWACS_SOUND_CTRL_CNTLERR) != 0 &&
	                     (d->sound_ctrl & AWACS_SOUND_CTRL_IEE) != 0;
	const uint8_t next = (port_irq || err_irq) ? 1u : 0u;
	if (next != d->irq_asserted) {
		d->irq_asserted = next;
		if (d->irq_fn)
			d->irq_fn(d->irq_opaque, next != 0);
	}
}

void DevAwacsReset(AwacsDevice *d, uint32_t base)
{
	if (!d)
		return;
	memset(d, 0, sizeof(*d));
	d->base = base;
	// Speakers and headphones start muted at reset until the OS configures mixer gain.
	d->codec_regs[1] = (uint16_t)AUDIO_AWACS_REGISTER_1_MUTE_MASK;
	// Start real-time DAC byte credit ready for initial descriptor kickoff.
	d->tx_byte_budget = AWACS_TX_MAX_CREDIT_BYTES;
	d->tx_budget_rem = 0;
	d->rx_burst_pending = 1u;
}

void DevAwacsBindIRQ(AwacsDevice *d, AwacsIRQFn fn, void *opaque)
{
	if (!d)
		return;
	d->irq_fn = fn;
	d->irq_opaque = opaque;
}

void DevAwacsBindHostSink(AwacsDevice *d, const AwacsHostSink *sink)
{
	if (!d)
		return;
	if (sink)
		d->host_sink = *sink;
	else
		memset(&d->host_sink, 0, sizeof(d->host_sink));
}

int DevAwacsSampleRateHz(const AwacsDevice *d)
{
	if (!d)
		return 44100;
	const uint32_t idx = (d->sound_ctrl & AWACS_SOUND_CTRL_RATE_MASK) >>
	                     AWACS_SOUND_CTRL_RATE_SHIFT;
	return kAwacsSampleRates[idx & 7u];
}

bool DevAwacsOutputMuted(const AwacsDevice *d)
{
	if (!d)
		return true;
	// Internal speaker output is selected when headphone sense is absent (0):
	// bit 7 mutes speaker; bit 9 mutes headphone (often set while speaker plays).
	const bool spk_muted = (d->codec_regs[1] & AUDIO_AWACS_REGISTER_1_SPEAKER_MUTE) != 0;
	const bool low_power = audio_awacs_reg6_is_low_power(d->codec_regs[6]);
	return spk_muted || low_power;
}

uint32_t DevAwacsComputeCodecStat(const AwacsDevice *d)
{
	if (!d)
		return 0u;
	// When Screamer register 7 bit 0 is set, bits [15:4] return the selected
	// shadow codec register so drivers can read back gain/power state.
	if (d->codec_regs[7] & AUDIO_AWACS_REGISTER_7_READBACK) {
		const uint8_t target = audio_awacs_decode_reg7_address(d->codec_regs[7]);
		return AUDIO_AWACS_STATUS_CODEC_READY |
		       ((uint32_t)d->codec_regs[target & 7u] << AUDIO_AWACS_STATUS_READBACK_SHIFT);
	}
	return AUDIO_AWACS_STATUS_CODEC_READY |
	       (uint32_t(AUDIO_AWACS_REVISION_SCREAMER) << AUDIO_AWACS_STATUS_REVISION_SHIFT) |
	       (1u << AUDIO_AWACS_STATUS_MFG_SHIFT); // Crystal Semiconductor, internal speaker (in_sense=0)
}

uint64_t DevAwacsRead(void *opaque, uint32_t addr, unsigned size)
{
	AwacsDevice *d = (AwacsDevice *)opaque;
	d->reads++;
	if (size != 4 || addr < d->base || addr >= d->base + AWACS_REGION_SPAN ||
	    ((addr - d->base) & 3u)) {
		awacs_warn(d, "awacs: non-32-bit or unaligned read");
		return 0xffffffffu;
	}

	const uint32_t off = addr - d->base;
	uint32_t val = 0;
	switch (off) {
	case AWACS_REG_SOUND_CTRL:
		val = d->sound_ctrl;
		break;
	case AWACS_REG_CODEC_CTRL:
		// Control command executes synchronously on write, so NEWECMD busy bit is clear.
		val = d->codec_ctrl & ~AWACS_CODEC_CTRL_NEWECMD;
		break;
	case AWACS_REG_CODEC_STAT:
		val = DevAwacsComputeCodecStat(d);
		break;
	case AWACS_REG_CLIP_CNT:
		val = d->clip_cnt;
		d->clip_cnt = 0;
		break;
	case AWACS_REG_BYTESWAP:
		val = d->byteswap;
		break;
	case AWACS_REG_FRAME_COUNT:
		val = d->frame_count;
		break;
	default:
		awacs_warn(d, "awacs: read from unknown register offset");
		val = 0;
		break;
	}
	return awacs_bswap32(val);
}

void DevAwacsWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value64)
{
	AwacsDevice *d = (AwacsDevice *)opaque;
	d->writes++;
	if (size != 4 || addr < d->base || addr >= d->base + AWACS_REGION_SPAN ||
	    ((addr - d->base) & 3u)) {
		awacs_warn(d, "awacs: non-32-bit or unaligned write");
		return;
	}

	const uint32_t off = addr - d->base;
	const uint32_t val = awacs_bswap32((uint32_t)value64);
	switch (off) {
	case AWACS_REG_SOUND_CTRL: {
		// Status bits PORTCHG/CNTLERR are write-1-to-clear; other bits latch directly.
		const uint32_t w1c = val & (AWACS_SOUND_CTRL_PORTCHG | AWACS_SOUND_CTRL_CNTLERR);
		const uint32_t prev_status =
			d->sound_ctrl & (AWACS_SOUND_CTRL_PORTCHG | AWACS_SOUND_CTRL_CNTLERR);
		const uint32_t next_status = prev_status & ~w1c;
		const uint32_t cfg_mask = ~(AWACS_SOUND_CTRL_PORTCHG | AWACS_SOUND_CTRL_CNTLERR);
		d->sound_ctrl = (val & cfg_mask) | next_status;
		awacs_update_irq(d);
		break;
	}
	case AWACS_REG_CODEC_CTRL: {
		d->codec_ctrl_writes++;
		d->codec_ctrl = val & ~AWACS_CODEC_CTRL_NEWECMD;
		const uint32_t reg = (val >> AWACS_CODEC_CTRL_REG_SHIFT) & AWACS_CODEC_CTRL_REG_MASK;
		d->codec_regs[reg] = (uint16_t)(val & AWACS_CODEC_CTRL_DATA_MASK);
		break;
	}
	case AWACS_REG_CODEC_STAT:
		// CODEC_STAT is read-only.
		break;
	case AWACS_REG_CLIP_CNT:
		d->clip_cnt = 0;
		break;
	case AWACS_REG_BYTESWAP:
		d->byteswap = val & 1u;
		break;
	case AWACS_REG_FRAME_COUNT:
		d->frame_count = val;
		break;
	default:
		awacs_warn(d, "awacs: write to unknown register offset");
		break;
	}
}

static void awacs_convert_and_scale(const uint8_t *raw, size_t frame_count,
                                      bool little_endian, bool muted,
                                      int32_t gain_l, int32_t gain_r,
                                      int16_t *out)
{
	if (muted) {
		memset(out, 0, frame_count * 2u * sizeof(int16_t));
		return;
	}
	for (size_t i = 0; i < frame_count; ++i) {
		const size_t b = i * 4u;
		uint16_t u0, u1;
		if (little_endian) {
			u0 = (uint16_t)raw[b + 0] | ((uint16_t)raw[b + 1] << 8);
			u1 = (uint16_t)raw[b + 2] | ((uint16_t)raw[b + 3] << 8);
		} else {
			u0 = ((uint16_t)raw[b + 0] << 8) | (uint16_t)raw[b + 1];
			u1 = ((uint16_t)raw[b + 2] << 8) | (uint16_t)raw[b + 3];
		}
		const int32_t l = ((int32_t)(int16_t)u0 * gain_l) >> 15;
		const int32_t r = ((int32_t)(int16_t)u1 * gain_r) >> 15;
		out[i * 2u + 0] = (int16_t)l;
		out[i * 2u + 1] = (int16_t)r;
	}
}

int DevAwacsTxTransfer(DbdmaChannel *chan, void *opaque, int output,
                       uint32_t guest_addr, uint32_t req_bytes,
                       int is_last, uint32_t *residual)
{
	(void)is_last;
	AwacsDevice *d = (AwacsDevice *)opaque;
	if (!d || !chan || !output || !residual)
		return -1;

	// Screamer DMA transfers 16-bit stereo frames (4 bytes/frame); ignore trailing partial bytes cleanly.
	const uint32_t aligned_bytes = req_bytes & ~3u;
	if (aligned_bytes == 0) {
		*residual = req_bytes;
		return DBDMA_XFER_OK;
	}

	// Pace TX DMA against real-time DAC sample rate (plus a small signed credit)
	// in both open-stream and nosound modes so guest chains ending in STOP cannot
	// finish synchronously in 0 ms and thrash ISR/RUN=0/RUN=1 loops. Single large
	// descriptors (up to 65,536 B for reqCount==0) still execute whenever
	// tx_byte_budget > 0, going temporarily negative and repaying over elapsed ticks.
	if (d->tx_byte_budget <= 0) {
		d->tx_throttled++;
		return DBDMA_XFER_NOT_READY;
	}

	const int host_queued = d->host_sink.queued_ms
		? d->host_sink.queued_ms(d->host_sink.opaque)
		: -1;
	if (host_queued >= (int)AWACS_TX_WATERMARK_MS) {
		d->tx_throttled++;
		return DBDMA_XFER_NOT_READY;
	}

	const uint16_t spk_reg = d->codec_regs[4];
	const int32_t gain_l = kAwacsAttenQ15[(spk_reg >> 6) & 0xfu];
	const int32_t gain_r = kAwacsAttenQ15[spk_reg & 0xfu];
	const bool muted = DevAwacsOutputMuted(d);
	const bool little_endian = (d->byteswap & 1u) != 0;
	const int rate_hz = DevAwacsSampleRateHz(d);

	uint8_t raw_buf[kAwacsScratchFrames * 4u];
	int16_t pcm_buf[kAwacsScratchFrames * 2u];
	uint32_t offset = 0;
	while (offset < aligned_bytes) {
		uint32_t chunk = aligned_bytes - offset;
		if (chunk > sizeof(raw_buf))
			chunk = (uint32_t)sizeof(raw_buf);
		if (DbdmaReadGuest(chan, guest_addr + offset, raw_buf, chunk) != 0)
			return -1;
		const size_t frames = chunk / 4u;
		if (d->host_sink.push_pcm) {
			awacs_convert_and_scale(raw_buf, frames, little_endian, muted,
			                        gain_l, gain_r, pcm_buf);
			d->host_sink.push_pcm(d->host_sink.opaque, pcm_buf, frames, rate_hz);
		}
		offset += chunk;
	}

	d->tx_descriptors++;
	d->tx_bytes += aligned_bytes;
	d->tx_byte_budget -= (int64_t)aligned_bytes;
	d->frame_count += aligned_bytes / 4u;
	*residual = 0;
	return DBDMA_XFER_OK;
}

int DevAwacsRxTransfer(DbdmaChannel *chan, void *opaque, int output,
                       uint32_t guest_addr, uint32_t req_bytes,
                       int is_last, uint32_t *residual)
{
	(void)is_last;
	AwacsDevice *d = (AwacsDevice *)opaque;
	if (!d || !chan || output || !residual)
		return -1;
	if (d->rx_burst_pending == 0)
		return DBDMA_XFER_NOT_READY;
	d->rx_burst_pending = 0;

	uint8_t zeros[1024];
	memset(zeros, 0, sizeof(zeros));
	uint32_t offset = 0;
	while (offset < req_bytes) {
		uint32_t chunk = req_bytes - offset;
		if (chunk > sizeof(zeros))
			chunk = (uint32_t)sizeof(zeros);
		if (DbdmaWriteGuest(chan, guest_addr + offset, zeros, chunk) != 0)
			return -1;
		offset += chunk;
	}
	d->rx_descriptors++;
	d->rx_bytes += req_bytes;
	*residual = 0;
	return DBDMA_XFER_OK;
}

void DevAwacsServiceTx(AwacsDevice *d, DbdmaChannel *tx_chan,
                       DbdmaChannel *rx_chan, uint32_t elapsed_ms)
{
	if (!d)
		return;
	d->rx_burst_pending = 1u;

	const uint64_t rate_hz = (uint64_t)DevAwacsSampleRateHz(d);
	const uint64_t numer = rate_hz * 4u * (uint64_t)elapsed_ms + (uint64_t)d->tx_budget_rem;
	const uint64_t add_bytes = numer / 1000u;
	d->tx_budget_rem = (uint32_t)(numer % 1000u);
	int64_t next_budget = d->tx_byte_budget + (int64_t)add_bytes;
	if (next_budget > AWACS_TX_MAX_CREDIT_BYTES)
		next_budget = AWACS_TX_MAX_CREDIT_BYTES;
	d->tx_byte_budget = next_budget;

	if (tx_chan) {
		const uint32_t st = tx_chan->regs[DBDMA_REG_STATUS >> 2];
		if ((st & (DBDMA_RUN | DBDMA_ACTIVE)) == (DBDMA_RUN | DBDMA_ACTIVE) &&
		    !(st & (DBDMA_PAUSE | DBDMA_DEAD))) {
			const int host_queued = d->host_sink.queued_ms
				? d->host_sink.queued_ms(d->host_sink.opaque)
				: -1;
			if (d->tx_byte_budget > 0 &&
			    (host_queued < 0 || host_queued < (int)AWACS_TX_WATERMARK_MS))
				DbdmaKick(tx_chan);
		}
	}

	if (rx_chan) {
		const uint32_t st = rx_chan->regs[DBDMA_REG_STATUS >> 2];
		if ((st & (DBDMA_RUN | DBDMA_ACTIVE)) == (DBDMA_RUN | DBDMA_ACTIVE) &&
		    !(st & (DBDMA_PAUSE | DBDMA_DEAD)))
			DbdmaKick(rx_chan);
	}
}

void DevAwacsOnTxStopped(AwacsDevice *d)
{
	// Deliberately keep host audio queued and preserve tx_byte_budget:
	// guests stop DBDMA (RUN=0) immediately after pushing short one-shot sound
	// buffers or Restart alert tones, and stop/start cycles must neither clip
	// queued audio nor mint free DAC output credit. ResetAwacs() clears the
	// host stream on machine Reset/Restart/shutdown.
	(void)d;
}

const char *DevAwacsTakePendingWarning(AwacsDevice *d)
{
	if (!d)
		return NULL;
	const char *w = d->warn_what;
	d->warn_what = NULL;
	return w;
}

size_t DevAwacsFormatStats(const AwacsDevice *d, char *buf, size_t buflen)
{
	if (!d || !buf || buflen == 0)
		return 0;
	const int n = snprintf(
		buf, buflen,
		"[AWACS] r=%llu w=%llu codec_w=%llu rate=%d muted=%d byteswap=%u "
		"tx_desc=%llu tx_bytes=%llu tx_throttled=%llu rx_desc=%llu unsupported=%llu",
		(unsigned long long)d->reads,
		(unsigned long long)d->writes,
		(unsigned long long)d->codec_ctrl_writes,
		DevAwacsSampleRateHz(d),
		DevAwacsOutputMuted(d) ? 1 : 0,
		(unsigned)(d->byteswap & 1u),
		(unsigned long long)d->tx_descriptors,
		(unsigned long long)d->tx_bytes,
		(unsigned long long)d->tx_throttled,
		(unsigned long long)d->rx_descriptors,
		(unsigned long long)d->unsupported);
	return n > 0 ? (size_t)n : 0;
}

bool AwacsDevice::SaveState(DeviceStateWriter &w) const
{
	if (!w.BeginBlock(kAwacsStateTag, kAwacsStateVersion))
		return false;
	if (!w.WriteU32(base) ||
	    !w.WriteU32(sound_ctrl) ||
	    !w.WriteU32(codec_ctrl) ||
	    !w.WriteU32(clip_cnt) ||
	    !w.WriteU32(byteswap) ||
	    !w.WriteU32(frame_count) ||
	    !w.WriteU8(irq_asserted))
		return false;
	for (size_t i = 0; i < 8; ++i) {
		if (!w.WriteU16(codec_regs[i]))
			return false;
	}
	if (!w.WriteI64(tx_byte_budget) ||
	    !w.WriteU32(tx_budget_rem) ||
	    !w.WriteU8(rx_burst_pending))
		return false;
	return w.EndBlock();
}

bool AwacsDevice::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	uint32_t tag = 0;
	uint16_t version = 0;
	if (!r.ReadAnyBlock(&tag, &version, NULL, &sub) || tag != kAwacsStateTag ||
	    (version != kAwacsStateVersionLegacy && version != kAwacsStateVersion))
		return false;
	AwacsDevice tmp;
	DevAwacsReset(&tmp, base);
	if (!sub.ReadU32(&tmp.base) ||
	    !sub.ReadU32(&tmp.sound_ctrl) ||
	    !sub.ReadU32(&tmp.codec_ctrl) ||
	    !sub.ReadU32(&tmp.clip_cnt) ||
	    !sub.ReadU32(&tmp.byteswap) ||
	    !sub.ReadU32(&tmp.frame_count) ||
	    !sub.ReadU8(&tmp.irq_asserted))
		return false;
	for (size_t i = 0; i < 8; ++i) {
		if (!sub.ReadU16(&tmp.codec_regs[i]))
			return false;
	}
	if (version >= 2u) {
		if (!sub.ReadI64(&tmp.tx_byte_budget) ||
		    !sub.ReadU32(&tmp.tx_budget_rem) ||
		    !sub.ReadU8(&tmp.rx_burst_pending) ||
		    tmp.rx_burst_pending > 1u)
			return false;
	}
	// v1 snapshots keep DevAwacsReset()'s pacing defaults (~5 ms quantum),
	// which avoids corrupting DBDMA descriptor state on legacy restores.
	if (!sub.ExpectEOF())
		return false;
	tmp.irq_fn = irq_fn;
	tmp.irq_opaque = irq_opaque;
	tmp.host_sink = host_sink;
	*this = tmp;
	return true;
}
