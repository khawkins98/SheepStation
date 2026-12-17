/*
 *  dev_dbdma.h - Apple Descriptor-Based DMA channel register model.
 *
 *  This first slice models the exact control/status surface consumed by the
 *  KeyLargo ATA AIM at its OF `reg=<0x8800 0x100>` aperture.  The registers are
 *  little-endian on a big-endian PowerPC bus.  The model therefore stores the
 *  natural DBDMA values internally and byte-swaps at the MMIO boundary.
 *
 *  Scope is deliberately explicit: this has a synchronous callback-bound
 *  descriptor executor for stream-0..3 INPUT/OUTPUT, NOP and STOP, with the
 *  interrupt/branch/wait condition bits (#2524, QEMU mac_dbdma.c semantics).
 *  The live ATA channel is bound by default (NS_M18_ATAPI_DMA=0 disables) (packet DMA) or the
 *  older NS_M18_ATA_DBDMA_BIND exploration; production stays register-only.
 */

#ifndef DEV_DBDMA_H
#define DEV_DBDMA_H

#include <stddef.h>
#include <stdint.h>

#define DBDMA_REGION_SPAN     0x00000100u
#define DBDMA_ATA_CORE99_BASE 0xF3008800u
#define DBDMA_ATA_REGION_SPAN DBDMA_REGION_SPAN

// Register byte offsets within one DBDMA channel.
#define DBDMA_REG_CONTROL      0x00u
#define DBDMA_REG_STATUS       0x04u
#define DBDMA_REG_CMDPTR_HI    0x08u
#define DBDMA_REG_CMDPTR_LO    0x0cu
#define DBDMA_REG_INTR_SEL     0x10u
#define DBDMA_REG_BRANCH_SEL   0x14u
#define DBDMA_REG_WAIT_SEL     0x18u
#define DBDMA_REG_XFER_MODE    0x1cu

// Natural (post-little-endian-conversion) control/status bits.
#define DBDMA_RUN    0x8000u
#define DBDMA_PAUSE  0x4000u
#define DBDMA_FLUSH  0x2000u
#define DBDMA_WAKE   0x1000u
#define DBDMA_DEAD   0x0800u
#define DBDMA_ACTIVE 0x0400u
#define DBDMA_BT     0x0100u

// Each descriptor is 16 bytes, little-endian in guest memory.
#define DBDMA_DESCRIPTOR_SIZE 16u
#define DBDMA_CMD_MASK         0xf000u
#define DBDMA_CMD_OUTPUT_MORE  0x0000u
#define DBDMA_CMD_OUTPUT_LAST  0x1000u
#define DBDMA_CMD_INPUT_MORE   0x2000u
#define DBDMA_CMD_INPUT_LAST   0x3000u
// Apple DBDMA wire encodings (Linux arch/powerpc/include/asm/dbdma.h).
#define DBDMA_CMD_STORE_WORD   0x4000u
#define DBDMA_CMD_LOAD_WORD    0x5000u
#define DBDMA_CMD_NOP          0x6000u
#define DBDMA_CMD_STOP         0x7000u
#define DBDMA_KEY_MASK         0x0700u
#define DBDMA_KEY_STREAM3      0x0300u
#define DBDMA_KEY_REGS         0x0500u
#define DBDMA_KEY_SYSTEM       0x0600u
#define DBDMA_KEY_DEVICE       0x0700u
#define DBDMA_CONTROL_MASK     0x003fu
// Condition fields (QEMU mac_dbdma.h; Apple DBDMA "i", "b" and "w" fields).
#define DBDMA_INTR_MASK        0x0030u
#define DBDMA_BR_MASK          0x000cu
#define DBDMA_WAIT_MASK        0x0003u
#define DBDMA_COND_NEVER       0u
#define DBDMA_COND_IFSET       1u
#define DBDMA_COND_IFCLR       2u
#define DBDMA_COND_ALWAYS      3u
#define DBDMA_DEVSTAT          0x00ffu

// DbdmaTransferFn return values. A transfer that is "not ready" leaves the
// channel ACTIVE at the same descriptor; the device calls DbdmaKick when it
// has data (QEMU pmac_ide_atapi_transfer_cb "data not ready yet, wait for the
// channel to get restarted"). Any negative value kills the channel.
#define DBDMA_XFER_OK          0
#define DBDMA_XFER_NOT_READY   1

// Synchronous executor bound (#2524). A runaway branch loop marks the channel
// DEAD instead of spinning the CPU thread forever. 16384 4 KiB descriptors is
// 64 MiB, far above one ATAPI command (READ(12) of 65535 blocks is the cap and
// the 9.2.2 installer measured 12,948 READ(12)s over ~158k blocks).
#define DBDMA_MAX_DESCRIPTORS_PER_RUN 16384u

struct DbdmaChannel;
class DeviceStateWriter;
class DeviceStateReader;
typedef int (*DbdmaMemoryFn)(void *opaque, uint32_t guest_addr, void *buf,
                             size_t len, int write);
typedef int (*DbdmaTransferFn)(DbdmaChannel *d, void *opaque, int output,
                               uint32_t guest_addr, uint32_t request,
                               int is_last, uint32_t *residual);
typedef void (*DbdmaIRQFn)(void *opaque);

struct DbdmaChannel {
	uint32_t base;
	uint32_t regs[16];

	// Capture-only telemetry. Append future fields at the end.
	uint64_t reads;
	uint64_t writes;
	uint64_t control_writes;
	uint64_t run_starts;
	uint64_t run_stops;
	uint64_t unsupported;
	const char *warn_what;

	// Explicitly injected for tests/future devices; production stays unbound.
	DbdmaMemoryFn memory;
	void *memory_opaque;
	DbdmaTransferFn transfer;
	void *transfer_opaque;
	uint64_t descriptor_fetches;
	uint64_t descriptor_completions;
	uint64_t transfer_bytes;
	uint64_t transfer_failures;
	// #2524 descriptor-engine state and telemetry (appended).
	DbdmaIRQFn irq;
	void *irq_opaque;
	uint64_t irqs;              // descriptor/kill interrupt requests raised
	uint64_t branches;          // conditional branches taken
	uint64_t not_ready;         // transfers deferred for device data
	uint64_t kicks;             // device-side restarts
	uint8_t  executing;         // re-entrancy guard for the synchronous executor
	uint8_t  waiting;           // completion held by a WAIT condition
	uint32_t wait_residual;     // residual of the held completion

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r);
};

extern void DbdmaReset(DbdmaChannel *d, uint32_t base);
extern uint64_t DbdmaRead(void *opaque, uint32_t addr, unsigned size);
extern void DbdmaWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value);
extern void DbdmaBindMemory(DbdmaChannel *d, DbdmaMemoryFn memory, void *opaque);
extern void DbdmaBindTransfer(DbdmaChannel *d, DbdmaTransferFn transfer, void *opaque);
extern void DbdmaBindIRQ(DbdmaChannel *d, DbdmaIRQFn irq, void *opaque);
// Device-side restart after a DBDMA_XFER_NOT_READY stall (QEMU DBDMA_kick).
extern void DbdmaKick(DbdmaChannel *d);
extern int DbdmaReadGuest(DbdmaChannel *d, uint32_t guest_addr, void *buf, size_t len);
extern int DbdmaWriteGuest(DbdmaChannel *d, uint32_t guest_addr, const void *buf, size_t len);
extern const char *DbdmaTakePendingWarning(DbdmaChannel *d);
extern size_t DbdmaFormatStats(const DbdmaChannel *d, char *buf, size_t buflen);
extern bool DbdmaHasInFlightDMA(const DbdmaChannel *d);

#endif
