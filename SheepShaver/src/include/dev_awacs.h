/*
 *  dev_awacs.h - Apple Screamer/AWACS audio codec & KeyLargo DBDMA interface.
 *
 *  Behavioral clean-room reimplementation from public hardware documentation,
 *  Linux `sound/ppc/awacs.h` + `sound/ppc/awacs.c` (GPL-2.0-or-later),
 *  MAME `awacs_macrisc.cpp` (BSD-3-Clause), and `mcayland/openbios`
 *  `drivers/macio.c` (GPL-2.0) KeyLargo davbus/screamer contract.
 *  No external source code is copied.
 *
 *  MacIO guest-physical apertures (KeyLargo / PowerMac3,1 Core99):
 *    - Codec/control: 0xF3014000..0xF3014FFF (davbus@14000, span 0x1000)
 *    - TX DBDMA:      0xF3008000..0xF30080FF (span 0x100)
 *    - RX DBDMA:      0xF3008100..0xF30081FF (span 0x100)
 *
 *  Little-endian registers on a big-endian PowerPC bus: natural 32-bit
 *  register values are byte-swapped at the MMIO boundary. House rules:
 *  no stdio and no heap allocation on any MMIO or DBDMA transfer hot path.
 */

#ifndef DEV_AWACS_H
#define DEV_AWACS_H

#include <stddef.h>
#include <stdint.h>

#define AWACS_CORE99_BASE          0xF3014000u
#define AWACS_REGION_SPAN          0x00001000u
#define DBDMA_AWACS_TX_CORE99_BASE 0xF3008000u
#define DBDMA_AWACS_RX_CORE99_BASE 0xF3008100u

// Little-endian register offsets within davbus@14000 (stride 0x10).
#define AWACS_REG_SOUND_CTRL 0x00u
#define AWACS_REG_CODEC_CTRL 0x10u
#define AWACS_REG_CODEC_STAT 0x20u
#define AWACS_REG_CLIP_CNT    0x30u
#define AWACS_REG_BYTESWAP    0x40u
#define AWACS_REG_FRAME_COUNT 0x50u

// SOUND_CTRL bits (Linux sound/ppc/awacs.h).
#define AWACS_SOUND_CTRL_RATE_SHIFT 8u
#define AWACS_SOUND_CTRL_RATE_MASK  (0x7u << AWACS_SOUND_CTRL_RATE_SHIFT)
#define AWACS_SOUND_CTRL_CNTLERR    (1u << 11)
#define AWACS_SOUND_CTRL_PORTCHG    (1u << 12)
#define AWACS_SOUND_CTRL_IEE        (1u << 13)
#define AWACS_SOUND_CTRL_IEPC       (1u << 14)

// CODEC_CTRL bits.
#define AWACS_CODEC_CTRL_NEWECMD    (1u << 24)
#define AWACS_CODEC_CTRL_REG_SHIFT  12u
#define AWACS_CODEC_CTRL_REG_MASK   0x7u
#define AWACS_CODEC_CTRL_DATA_MASK  0x0fffu

// Shared by the DMA scheduler and SDL3 startup alignment.
#define AWACS_SERVICE_MS            5u
// Target host playback buffer depth before TX DBDMA paces via NOT_READY.
// Sized above a single 16 KiB descriptor (~93 ms at 44.1 kHz stereo) so normal
// large audio buffers keep streaming without artificial stalls.
#define AWACS_TX_WATERMARK_MS       120u
// Maximum real-time DAC output credit (bytes) buffered ahead of elapsed ticks
// (~5.8 ms at 44.1 kHz stereo 16-bit). Strictly smaller than Sound Manager's
// 2,048-byte half-buffer / 4,096-byte Mac OS 9.2.2 CD TX ring so WR CONTROL
// (RUN=1) never races through an entire chain synchronously and loops ISR->RUN=0.
#define AWACS_TX_MAX_CREDIT_BYTES   1024

struct DbdmaChannel;
class DeviceStateWriter;
class DeviceStateReader;

typedef void (*AwacsIRQFn)(void *opaque, bool asserted);
typedef void (*AwacsHostTxPushFn)(void *opaque, const int16_t *samples,
                                  size_t frame_count, int sample_rate_hz);
typedef int (*AwacsHostTxQueuedMsFn)(void *opaque);
typedef void (*AwacsHostTxClearFn)(void *opaque);

struct AwacsHostSink {
	AwacsHostTxPushFn push_pcm;
	AwacsHostTxQueuedMsFn queued_ms;
	AwacsHostTxClearFn clear_stream;
	void *opaque;
};

struct AwacsDevice {
	uint32_t base;

	// Natural little-endian MMIO register state.
	uint32_t sound_ctrl;
	uint32_t codec_ctrl;
	uint32_t clip_cnt;
	uint32_t byteswap;
	uint32_t frame_count;
	uint16_t codec_regs[8];

	// Bound outside the MMIO path; cleared on Reset.
	AwacsIRQFn irq_fn;
	void *irq_opaque;
	AwacsHostSink host_sink;

	// Codec IRQ line state (from SOUND_CTRL IEPC/IEE vs PORTCHG/CNTLERR).
	uint8_t irq_asserted;

	// DBDMA pacing state (serialized in v2; v1 snapshots fall back to Reset defaults).
	// Signed DAC byte credit: goes negative when a descriptor exceeds current
	// credit and repays deterministically on 5 ms ticks (capped at +AWACS_TX_MAX_CREDIT_BYTES).
	int64_t tx_byte_budget;
	uint32_t tx_budget_rem;
	uint8_t rx_burst_pending;

	// Telemetry / diagnostics (MMIO lock protected; formatted off hot path).
	uint64_t reads;
	uint64_t writes;
	uint64_t codec_ctrl_writes;
	uint64_t tx_descriptors;
	uint64_t tx_bytes;
	uint64_t tx_throttled;
	uint64_t rx_descriptors;
	uint64_t rx_bytes;
	uint64_t unsupported;
	const char *warn_what;

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r);
};

// Reset registers and pacing state for cold boot or Restart.
extern void DevAwacsReset(AwacsDevice *d, uint32_t base);

// MMIO accessors (byte-swapped LE32 on the big-endian PowerPC bus).
extern uint64_t DevAwacsRead(void *opaque, uint32_t addr, unsigned size);
extern void DevAwacsWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value);

// Binding seams (wired after DevAwacsReset).
extern void DevAwacsBindIRQ(AwacsDevice *d, AwacsIRQFn fn, void *opaque);
extern void DevAwacsBindHostSink(AwacsDevice *d, const AwacsHostSink *sink);

// Helpers returning the decoded Screamer sample rate (Hz) and active output mute.
extern int DevAwacsSampleRateHz(const AwacsDevice *d);
extern bool DevAwacsOutputMuted(const AwacsDevice *d);

// Screamer codec STATUS value computed from current codec_regs[] state.
extern uint32_t DevAwacsComputeCodecStat(const AwacsDevice *d);

// DBDMA stream callbacks matching DbdmaTransferFn.
extern int DevAwacsTxTransfer(DbdmaChannel *chan, void *opaque, int output,
                              uint32_t guest_addr, uint32_t req_bytes,
                              int is_last, uint32_t *residual);
extern int DevAwacsRxTransfer(DbdmaChannel *chan, void *opaque, int output,
                              uint32_t guest_addr, uint32_t req_bytes,
                              int is_last, uint32_t *residual);

// Periodic service hook (e.g. 5 ms scheduler tick) to kick paced DBDMA rings.
extern void DevAwacsServiceTx(AwacsDevice *d, DbdmaChannel *tx_chan,
                              DbdmaChannel *rx_chan, uint32_t elapsed_ms);

// Clear queued host playback immediately when guest stops or pauses TX DBDMA.
extern void DevAwacsOnTxStopped(AwacsDevice *d);

// Diagnostics formatters (safe outside MMIO hot path).
extern const char *DevAwacsTakePendingWarning(AwacsDevice *d);
extern size_t DevAwacsFormatStats(const AwacsDevice *d, char *buf, size_t buflen);

#endif // DEV_AWACS_H
