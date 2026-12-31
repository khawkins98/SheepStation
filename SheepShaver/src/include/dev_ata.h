/*
 *  dev_ata.h - Native polled-PIO IDE/ATA MMIO transport (Machine Layer, disk-mount
 *  milestone Plate 2 — #101 successor, T0-1 register-map spec).
 *
 *  This is the block-transport primitive HEAVY is missing: the OF-CI tree already
 *  advertises `.../ata-3@20000/disk@0` (openfirmware_ci.cpp BOOTPATH_DISK) with
 *  nothing backing it.  This device fills that aperture so the ROM's ATA Manager and
 *  real KeyLargo AIM can discover a target and eventually mount a volume.  The live AIM
 *  now drives this exact taskfile during AddBus.  Same faithfulness class as
 *  dev_via6522 / dev_cuda: hardware
 *  beneath the sequence, RATIFIED R5 (milestone doc §5).  FORGE LINE (hard): this
 *  transport NEVER host-writes NR/CFM/[0x1da4]; it serves real blocks from a real
 *  HFS image and lets the guest's own DeviceMgr/FileMgr do the mount.
 *
 *  -------------------------------------------------------------------------------
 *  Aperture (OURS, NOT the QEMU oracle's).  base = REG_MACIO 0xF3000000 + 0x20000
 *  = 0xF3020000 (T0-1, milestone §4).  Rule 0: the T0-1 oracle corpus captured the
 *  same node at QEMU's 0x80020000 — do NOT cite that; ours is the Core99 mac-io BAR.
 *
 *  IDE taskfile (MEASURED, regnum x 0x10 — T0-1 corpus oracle-901-ata-transport.log):
 *    +0x00  Data          (16-bit PIO FIFO)
 *    +0x10  Error (rd) / Features (wr)      (8-bit)
 *    +0x20  SectorCount                     (8-bit)
 *    +0x30  LBA low                         (8-bit)
 *    +0x40  LBA mid                         (8-bit)
 *    +0x50  LBA high                        (8-bit)
 *    +0x60  Device/Head  (drive-select + LBA-mode bit 0x40)   (8-bit)
 *    +0x70  Status (rd) / Command (wr)      (8-bit)
 *    +0x160 AltStatus (rd) / DevControl (wr)  (8-bit; spec, control block)
 *
 *  Data protocol: PIO taskfile plus the standard ATA INTRQ line. The separate OF-described DBDMA channel
 *  (`dev_dbdma`) is touched during AIM initialization. It has a callback-bound descriptor
 *  executor, but no ATA data transfer binds it yet. Synchronous complete-in-place: the
 *  data is served the moment the Command is written, so a Status poll immediately
 *  reads BSY=0/DRQ=1. If nIEN is clear, that command-ready transition asserts
 *  INTRQ; reading Status (not AltStatus) deasserts it. This is the exact contract
 *  the live KeyLargo AIM consumes after issuing IDENTIFY with DeviceControl=0x08.
 *  Since #2604/#2524 the pending state is per device (ATA-4 §9): only the
 *  selected device drives INTRQ and a Status read acknowledges only that device;
 *  NS_M18_ATA_PER_DEVICE_INTRQ=0 restores the old single channel latch.
 *
 *  CURRENT ORACLE BOUNDS: the real Mac ROM KeyLargo AIM is now observed issuing its
 *  AddBus probe against this model. A Finder-reaching QEMU Core99 differential pins
 *  reset status 0x50 and selected absent-slave Status/AltStatus 0x00 while preserving
 *  taskfile 55/AA readback. QEMU later uses ATAPI because its boot medium is a CD; that
 *  medium-specific command sequence is not treated as a requirement for our ATA disk.
 *  A backed real-AIM run completes IDENTIFY(0xEC), then issues INITIALIZE DEVICE
 *  PARAMETERS(0x91) and legacy-CHS READ SECTORS(0x20), with each IRQ retired through
 *  source 0x0d. The QEMU oracle pins that first read as C=0/H=0/S=1 after 16/63
 *  initialization; the model resolves both CHS and LBA28 through the same block backend.
 *
 *  Data-port byte order (QEMU + live-guest measured): the model's 16-bit Data FIFO
 *  returns natural ATA words (low byte = buffer[idx], high byte = buffer[idx+1]),
 *  matching QEMU `ide_data_readw`. Core99's MacIO IDE MemoryRegionOps is
 *  DEVICE_LITTLE_ENDIAN, so main_unix's bus wrapper swaps multi-byte Data-port
 *  values at the big-endian PPC architectural boundary. The discriminator was the
 *  real AIM's post-IDENTIFY taskfile: without the bus swap it wrote head/count
 *  `0xef/0x00` and `.ATALoad` divided by zero; the QEMU oracle writes
 *  `0xaf/0x3f`, then commands `0x91 -> 0x20`.
 *  -------------------------------------------------------------------------------
 *
 *  House rules (MACHINE-LAYER-PLAN §2g): the register read/write trampolines take
 *  NO malloc and NO stdio (warnings are latched — AtaTakePendingWarning, the VIA
 *  idiom).  DIVERGENCE (documented + deliberate): a synchronous PIO block transport
 *  MUST fetch image bytes on the Command-write path.  The file backend uses a raw
 *  pread(2) on a cached fd (no stdio buffering, no malloc) — a blocking syscall that
 *  models real PIO latency; it runs under the owning MMIO region lock like every
 *  other device path.  The unit test backs the device with an in-memory buffer, so
 *  the transport is proven WITHOUT any file I/O or a boot.  Telemetry fields live at
 *  the end of the struct; append any future fields LAST (struct-layout rule).
 *
 *  Clean-room storage flush durability (StopStorage -> FlushWritableStorage,
 *  F_FULLFSYNC on macOS, ATA 0xE7/0xEA FLUSH CACHE) and preflight media bounds check.
 *
 *  Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 *  (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 *  src/block.c, src/ata.c, product/InstallCore.swift, GPL-2.0-or-later):
 *    - F_FULLFSYNC on explicit flush and teardown; ATA 0xE7/0xEA failing with
 *      device error rather than silent success when durability fails;
 *    - APM / HFS+ / bare-HFS volume bitmap extent check against logical st_size.
 *  Implemented independently against SheepStation's NewWorldMachine, AtaDevice,
 *  AtapiDevice, UsbMassStorage, and sheeplib/preflight.py contracts.
 */

#ifndef DEV_ATA_H
#define DEV_ATA_H

#include <stddef.h>
#include <stdint.h>
#include "dev_atapi.h"

// Aperture (OURS — Core99 mac-io BAR + 0x20000; T0-1 milestone §4).
#define ATA_CORE99_BASE   0xF3020000u
#define ATA_REGION_SPAN   0x00000200u   // covers taskfile 0x00..0x70 + control 0x160

// Env knobs (default-OFF machine model, wired in Unix/main_unix.cpp):
//   NS_M18_DEV_ATA=1              register dev_ata on the bus at ATA_CORE99_BASE
//   NS_M18_ATA_IMAGE=/path/to.dsk back it with this HFS image (no user-disk default)
#define ATA_ENV_GATE      "NS_M18_DEV_ATA"
#define ATA_ENV_IMAGE     "NS_M18_ATA_IMAGE"
#define ATA_ENV_SLAVE_IMAGE "NS_M18_ATA_SLAVE_IMAGE"
#define ATA_ENV_SLAVE_REMOVABLE "NS_M18_ATA_SLAVE_REMOVABLE"
#define ATA_ENV_ATAPI_IMAGE "NS_M18_ATAPI_IMAGE"

// Taskfile register offsets (regnum x 0x10 — MEASURED, T0-1).
#define ATA_REG_DATA      0x00u
#define ATA_REG_ERROR     0x10u   // read
#define ATA_REG_FEATURES  0x10u   // write
#define ATA_REG_SECCOUNT  0x20u
#define ATA_REG_LBA_LOW   0x30u
#define ATA_REG_LBA_MID   0x40u
#define ATA_REG_LBA_HIGH  0x50u
#define ATA_REG_DEVICE    0x60u
#define ATA_REG_STATUS    0x70u   // read
#define ATA_REG_COMMAND   0x70u   // write
#define ATA_REG_ALTSTATUS 0x160u  // read
#define ATA_REG_DEVCTRL   0x160u  // write
#define ATA_REG_TIMING    0x200u  // read/write, 32-bit KeyLargo controller timing

// Status register bits.
#define ATA_SR_BSY   0x80u   // busy
#define ATA_SR_DRDY  0x40u   // device ready
#define ATA_SR_DF    0x20u   // device fault
#define ATA_SR_DSC   0x10u   // device seek complete
#define ATA_SR_DRQ   0x08u   // data request (FIFO has/wants a word)
#define ATA_SR_ERR   0x01u   // error (consult Error register)

// Error register bits.
#define ATA_ER_WP    0x40u   // removable medium is write-protected
#define ATA_ER_MC    0x20u   // medium was inserted since the last status query
#define ATA_ER_MCR   0x08u   // device/user requested medium removal
#define ATA_ER_ABRT  0x04u   // command aborted
#define ATA_ER_NM    0x02u   // no medium present

// Device/Head register bits.
#define ATA_DEV_LBA  0x40u   // LBA addressing mode
#define ATA_DEV_DRV  0x10u   // drive select (1 = drive 1)

// DevControl bits.
#define ATA_DC_SRST  0x04u   // software reset
#define ATA_DC_NIEN  0x02u   // interrupt disable

// Commands.
#define ATA_CMD_RECALIBRATE    0x10u   // 0x10..0x1F (ATA-1..4 WIN_RECAL, HD only)
#define ATA_CMD_READ_SECTORS   0x20u
#define ATA_CMD_WRITE_SECTORS  0x30u
#define ATA_CMD_READ_DMA        0xC8u
#define ATA_CMD_READ_DMA_NORET  0xC9u
#define ATA_CMD_WRITE_DMA       0xCAu
#define ATA_CMD_WRITE_DMA_NORET 0xCBu
#define ATA_CMD_INIT_PARAMS    0x91u
#define ATA_CMD_GET_MEDIA_STATUS 0xDAu
#define ATA_CMD_MEDIA_LOCK     0xDEu
#define ATA_CMD_MEDIA_UNLOCK   0xDFu
#define ATA_CMD_IDENTIFY       0xECu
#define ATA_CMD_MEDIA_EJECT    0xEDu
#define ATA_CMD_PACKET          0xA0u
#define ATA_CMD_IDENTIFY_PACKET 0xA1u
#define ATA_CMD_DEVICE_RESET    0x08u   // packet devices only (ATA/ATAPI-6 §8.10)
#define ATA_CMD_SET_FEATURES   0xEFu
// ATA power management feature set (ATA/ATAPI-6 T13/1410D §6.11, §8.x).
// 0x94-0x99 are the ATA-3 legacy aliases (QEMU hw/ide/core.c WIN_*2, HD only).
#define ATA_CMD_STANDBY_IMMEDIATE 0xE0u
#define ATA_CMD_IDLE_IMMEDIATE    0xE1u
#define ATA_CMD_STANDBY           0xE2u
#define ATA_CMD_IDLE              0xE3u
#define ATA_CMD_CHECK_POWER_MODE  0xE5u
#define ATA_CMD_SLEEP             0xE6u
#define ATA_CMD_FLUSH_CACHE       0xE7u
#define ATA_CMD_FLUSH_CACHE_EXT   0xEAu
#define ATA_CMD_STANDBY_IMMEDIATE_OLD 0x94u
#define ATA_CMD_IDLE_IMMEDIATE_OLD    0x95u
#define ATA_CMD_STANDBY_OLD           0x96u
#define ATA_CMD_IDLE_OLD              0x97u
#define ATA_CMD_CHECK_POWER_MODE_OLD  0x98u
#define ATA_CMD_SLEEP_OLD             0x99u
// Per-device power mode (AtaDevice::pm_state). 0 = Active so AtaReset's memset
// is the power-on state.
#define ATA_PM_ACTIVE  0u
#define ATA_PM_IDLE    1u
#define ATA_PM_STANDBY 2u
#define ATA_PM_SLEEP   3u

// SET FEATURES subcommands exercised by the same-ROM QEMU Core99 disk path.
#define ATA_FEAT_ENABLE_WRITE_CACHE    0x02u
#define ATA_FEAT_SET_TRANSFER_MODE     0x03u
#define ATA_FEAT_ENABLE_READ_LOOKAHEAD 0xAAu
#define ATA_FEAT_ENABLE_MEDIA_STATUS   0x95u
#define ATA_FEAT_DISABLE_MEDIA_STATUS  0x31u

#define ATA_SECTOR_SIZE  512u

// Backend: a pluggable block source.  read/write one 512-byte sector at `lba`.
// Return 0 on success, -1 on error.  opaque = AtaBackend::opaque.
typedef int (*AtaReadSectorFn)(void *opaque, uint64_t lba, uint8_t *buf512);
typedef int (*AtaWriteSectorFn)(void *opaque, uint64_t lba, const uint8_t *buf512);
typedef int (*AtaFlushFn)(void *opaque);
typedef void (*AtaIRQOutputFn)(void *opaque, bool asserted);

struct AtaBackend {
	void            *opaque;
	AtaReadSectorFn  read_sector;
	AtaWriteSectorFn write_sector;   // NULL => read-only
	uint64_t         total_sectors;  // drives IDENTIFY capacity + LBA bounds
	int              read_only;       // 1 => WRITE SECTORS aborts
	AtaFlushFn       flush;           // NULL => use file flush or no-op
};

class DeviceStateWriter;
class DeviceStateReader;

struct AtaDevice {
	uint32_t base;                    // guest-physical region base
	AtaBackend backend;
	AtaBackend slave_backend;           // optional device 1 (ATA_DEV_DRV)
	uint8_t slave_present;
	AtapiDevice atapi;                  // optional packet CD at configured device select
	uint8_t atapi_present;
	uint8_t atapi_device;               // 0 = master, ATA_DEV_DRV = slave

	// --- live taskfile registers (raw readback storage) ---
	uint8_t  features;
	uint8_t  error;
	uint8_t  seccount;
	uint8_t  lba_low, lba_mid, lba_high;
	uint8_t  device;                  // drive-select + LBA-mode
	uint8_t  status;
	uint8_t  devctrl;

	// --- PIO data FIFO ---
	uint8_t  buf[ATA_SECTOR_SIZE];
	uint32_t data_idx;                // byte cursor into buf
	uint32_t data_len;                // valid bytes in buf (0 when idle)
	uint8_t  cur_cmd;                 // command in progress (0 = none)
	uint8_t  is_write_xfer;           // 1 = FIFO is a WRITE-SECTORS drain
	uint8_t  atapi_packet_phase;      // 1 while collecting the 12-byte CDB
	uint8_t  atapi_probe_step;        // observed 55/aa SC/SN presence probe state
	uint8_t  atapi_cdb[12];
	uint64_t cur_lba;                 // next LBA to transfer
	uint32_t sectors_left;            // sectors remaining after the buffered one

	// --- telemetry (§2g capture-only) ---
	uint64_t reads, writes;
	uint64_t identify_cmds, init_params_cmds, read_cmds, write_cmds, bad_cmds, aborts;
	uint64_t sectors_read, sectors_written;
	uint64_t backend_errors;
	uint64_t command_seq;
	uint64_t first_identify_seq, first_init_params_seq, first_read_seq;
	uint8_t active_heads;              // INITIALIZE DEVICE PARAMETERS: head nibble + 1
	uint8_t active_sectors_per_track;  // INITIALIZE DEVICE PARAMETERS: Sector Count

	// warning latch (VIA idiom: one pending at a time; taking it re-arms)
	uint8_t  warned;
	const char *warn_what;

	// --- selected-but-unpopulated device 1 telemetry (QEMU differential) ---
	uint64_t slave_selects, slave_commands;

	// --- ATA INTRQ output (bound after reset; append-only ABI discipline) ---
	uint8_t irq_pending;
	uint8_t irq_asserted;
	AtaIRQOutputFn irq_fn;
	void *irq_opaque;
	uint64_t irq_raises, irq_lowers;

	// --- SET FEATURES state + telemetry (append-only) ---
	uint8_t transfer_mode;
	uint8_t write_cache_enabled;
	uint8_t read_lookahead_enabled;
	uint64_t set_features_cmds, set_features_ok;
	uint64_t identify_packet_cmds, packet_cmds;
	uint32_t timing_config;
	uint64_t timing_reads, timing_writes;
	// Commands sent to a populated device 1. `slave_commands` above is the
	// historical absent-device counter; keep the two meanings explicit.
	uint64_t present_slave_commands;
	uint64_t present_slave_identify_cmds, present_slave_init_params_cmds;
	uint64_t present_slave_read_cmds, present_slave_write_cmds;
	uint64_t present_slave_sectors_read, present_slave_sectors_written;
	// A host media transition that raced an in-flight master command. Keep it
	// distinct until that command completes so its notification gets a fresh edge.
	uint8_t atapi_media_irq_deferred;
	// True-ATA removable state belongs to the device, not the medium backend:
	// IDENTIFY must keep working after eject so Mac OS can discover the drive.
	uint8_t slave_removable;
	uint8_t slave_media_present;
	uint8_t slave_media_changed;
	uint8_t slave_media_status_enabled;
	uint8_t slave_media_locked;
	uint64_t removable_status_cmds, removable_eject_cmds;
	uint64_t removable_eject_ok;
	uint64_t removable_lock_cmds, removable_unlock_cmds;
	// QEMU keeps one task-file register bank per selected target.  Retaining the
	// absent slave's probe values separately prevents a device-1 select from
	// replacing the present master's reset signature with ff/ff.
	uint8_t absent_slave_features;
	uint8_t absent_slave_seccount;
	uint8_t absent_slave_lba_low;
	uint8_t absent_slave_lba_mid;
	uint8_t absent_slave_lba_high;
	// #2524: channel data total (sectors + ATAPI blocks, both directions) at
	// the previous guest SRST, so the reset receipt can tell an init-time
	// reset from one that interrupts a channel that has already moved data.
	uint64_t srst_io_mark;
	// #2604/#2524 irq-cleared-before-iack receipt (observation only). Who the
	// pending INTRQ belongs to, the last command opcode, and the IDE0 IACK count
	// the PIC probe reported right after our rising edge (valid when
	// irq_iack_known). None of these feed back into device behaviour.
	uint8_t  irq_owner;               // ATA_IRQ_OWNER_*
	uint8_t  irq_owner_dev;           // DRV bit (0/1) of the owner
	uint8_t  irq_iack_known;          // 1 = irq_iacks_at_raise is a real sample
	uint8_t  last_cmd;                // last opcode written to Command
	uint64_t irq_iacks_at_raise;
	// #2604/#2524: per-device INTRQ (ATA-4 §9; WHY and limits above
	// selected_index() in dev_ata.cpp). per_device_irq=1 (default, NS_M18_ATA_PER_DEVICE_INTRQ unset
	// or 1) keeps one interrupt-pending bit per device; the line follows the
	// SELECTED device only. 0 = the legacy single channel latch (rollback).
	// In per-device mode `irq_pending` above is the derived line request
	// (dev_irq_pending[selected] || media_irq_pending, before nIEN), so every
	// existing reader keeps its meaning.
	uint8_t per_device_irq;
	uint8_t dev_irq_pending[2];         // index = DRV bit (0 = device 0, 1 = device 1)
	uint8_t media_irq_pending;          // host media-change notification (#657), channel-level
	uint64_t irq_reselect_raises;       // DEVICE writes that re-drove a parked pending
	uint64_t irq_deselect_parks;        // DEVICE writes that released the line, pending kept
	// #2524: ATA power management (WHY and limits above power_command() in
	// dev_ata.cpp). power_cmds=1 (default, NS_M18_ATA_POWER_CMDS unset or 1)
	// accepts the power command set and SET FEATURES PIO transfer mode on the
	// packet device; 0 restores the refusals exactly.
	uint8_t  power_cmds;
	uint8_t  pm_state[2];               // ATA_PM_*, index = DRV bit
	uint64_t pm_cmds;                   // power commands accepted (both devices)
	uint64_t pm_wakes;                  // Idle/Standby -> Active on a media command
	uint64_t pm_sleep_aborts;           // commands aborted because the target slept
	uint64_t pm_device_resets;          // #2658: DEVICE RESET accepted on the packet device
	uint64_t pkt_xfer_mode_ok;          // packet-device SET FEATURES 0x03 accepted
	// #2524 packet DMA (NS_M18_ATAPI_DMA default on; =0 off). atapi_dma advertises
	// and accepts Multiword DMA on the embedded CD; atapi_pkt_dma latches the
	// current PACKET's Features bit 0. dma_kick restarts a DBDMA channel that
	// stalled waiting for the data phase (bound after AtaReset, which clears it).
	uint8_t  atapi_dma;
	uint8_t  atapi_pkt_dma;
	void   (*dma_kick)(void *opaque);
	void    *dma_kick_opaque;
	uint64_t atapi_dma_not_ready;       // DMA transfer requests with no DMA data phase
	// #3242: per-command multi-sector file-backend PIO batch state. Active only
	// within a single READ SECTORS (0x20) or WRITE SECTORS (0x30) command backed
	// by AtaFileBackend; never caches across commands.
	uint64_t batch_start_lba;
	uint32_t batch_count;               // total sectors in active batch (0 = inactive)
	uint32_t batch_sector_idx;          // next sector index within batch [0..batch_count]
	uint8_t  batch_is_write;            // 1 = WRITE SECTORS batch, 0 = READ SECTORS batch
	uint8_t  batch_dev;                 // DRV bit (0 = master, 1 = slave) that owns batch
	uint64_t batch_read_syscalls;       // #3242: batched multi-sector pread() calls completed
	uint64_t batch_write_syscalls;      // #3242: batched multi-sector pwrite() calls completed
	// Fixed-disk Multiword DMA prototype (NS_M18_ATA_DISK_DMA, default OFF).
	uint8_t  disk_dma;                  // 1 = advertise MWDMA 0-2 & accept READ/WRITE DMA
	uint8_t  disk_mwdma_selected[2];    // 0 = none, 1..3 = MWDMA 0..2 per DRV
	uint8_t  dma_active;                // 0 = idle, 1 = READ DMA, 2 = WRITE DMA
	uint8_t  dma_dev;                   // DRV bit (0 = master, 1 = slave) owning active DMA
	uint64_t dma_start_lba;             // starting LBA of active DMA command
	uint32_t dma_total_bytes;           // total bytes of active DMA command
	uint32_t dma_offset;                // bytes transferred so far
	uint8_t *dma_stage_buf;             // file backend batch_buf or lazily allocated 128 KiB buffer
	uint64_t read_dma_cmds;
	uint64_t write_dma_cmds;
	uint64_t dma_sectors_read;
	uint64_t dma_sectors_written;
	uint64_t disk_dma_not_ready;
	uint64_t disk_dma_aborts;
	// Non-serialized telemetry (zeroed in LoadState() to preserve v1/v2 snapshots).
	uint64_t flush_cmds;
	// (append any future fields HERE, last)

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r);
};

// Power-on reset: zeroes everything, sets base + backend, applies ATA reset state
// (DRDY set, no command, empty FIFO).  Bind the backend BEFORE reset via this call.
extern void AtaReset(AtaDevice *d, uint32_t base, const AtaBackend *backend);
// Flush any whole sectors buffered in an active per-command WRITE SECTORS batch
// to the host file backend and clear per-command batch state. Callers with an
// initialized AtaDevice must call this before AtaReset() or AtaBackendCloseFile()
// so mid-command accepted sectors are not lost on restart or shutdown.
extern void AtaFlushPendingWrites(AtaDevice *d);
extern void AtaBindSlaveBackend(AtaDevice *d, const AtaBackend *backend);
// Mark device 1 as a True-ATA removable drive. Unlike unbinding a fixed slave,
// eject leaves the device discoverable and only changes its medium state.
extern void AtaConfigureRemovableSlave(AtaDevice *d, const AtaBackend *backend);
extern void AtaSetRemovableSlaveMedia(AtaDevice *d, const AtaBackend *backend);
extern void AtaBindAtapiBackend(AtaDevice *d, const AtapiBackend *backend);
// Configure a packet drive at master/slave independently of media presence.
// `backend == NULL` represents an empty but discoverable removable drive.
extern void AtaConfigureAtapi(AtaDevice *d, const AtapiBackend *backend, bool slave);
extern void AtaSetAtapiMedia(AtaDevice *d, const AtapiBackend *backend);

// Bind the device's standard INTRQ output after AtaReset (reset clears it).
extern void AtaBindIRQOutput(AtaDevice *d, AtaIRQOutputFn fn, void *opaque);

// NS_M18_ATA_PER_DEVICE_INTRQ (default on; "0" = legacy shared latch). AtaReset
// applies it; tests and callers may override per device after reset with this.
#define ATA_ENV_PER_DEVICE_INTRQ "NS_M18_ATA_PER_DEVICE_INTRQ"
extern void AtaSetPerDeviceIrq(AtaDevice *d, bool per_device);

// NS_M18_ATA_POWER_CMDS (default on; "0" = refuse power commands as before #2524
// power fidelity). AtaReset applies it; tests may override after reset.
#define ATA_ENV_POWER_CMDS "NS_M18_ATA_POWER_CMDS"
extern void AtaSetPowerCmds(AtaDevice *d, bool on);

// NS_M18_ATAPI_DMA (#2524; default ON since 2026-10-24, "0" = PIO-only rollback): the embedded CD advertises
// Multiword DMA 0-2, accepts SET FEATURES 0x03 MWDMA, and runs a PACKET whose
// Features bit 0 is set through the KeyLargo ATA DBDMA channel. "0"
// is the PIO-only device, byte-identical to before. AtaReset applies it;
// AtaAtapiDmaRequested() tells the emulator whether to bind the DBDMA engine.
#define ATA_ENV_ATAPI_DMA "NS_M18_ATAPI_DMA"
extern bool AtaAtapiDmaRequested(void);
extern void AtaSetAtapiDma(AtaDevice *d, bool on);
extern void AtaBindDmaKick(AtaDevice *d, void (*kick)(void *), void *opaque);
// DBDMA INPUT side of a DMA-mode PACKET data phase. Returns ATA_DMA_OK with
// *moved bytes copied into dst (fewer than len when the command ended),
// ATA_DMA_NOT_READY when no DMA data-in phase is active (the channel waits),
// or ATA_DMA_REFUSED for a direction the model does not run by DMA.
#define ATA_DMA_OK         0
#define ATA_DMA_NOT_READY  1
#define ATA_DMA_REFUSED   -1
extern int AtaAtapiDmaRead(AtaDevice *d, uint8_t *dst, uint32_t len, uint32_t *moved);
extern int AtaAtapiDmaActive(const AtaDevice *d);

// NS_M18_ATA_DISK_DMA (default ON; "0" = PIO-only rollback): fixed-disk
// Multiword DMA 0-2. When enabled (unset or "1"), fixed disks advertise MWDMA
// 0-2 in IDENTIFY, accept SET FEATURES 0x03 MWDMA 0-2 / PIO 0-4, and execute
// READ/WRITE DMA (0xC8-0xCB) through the KeyLargo ATA DBDMA channel. "0"
// restores PIO-only fixed disks cleanly.
#define ATA_ENV_DISK_DMA "NS_M18_ATA_DISK_DMA"
#define ATA_DISK_DMA_DEFAULT 1
/* Single source of truth for NS_M18_ATA_DISK_DMA policy shared by dev_ata.cpp
 * and openfirmware_ci.cpp (header-only so standalone OF-CI tests need no link
 * dependency on dev_ata.cpp). Only "1" or (when ATA_DISK_DMA_DEFAULT != 0)
 * unset enables fixed-disk MWDMA; "0" and unrecognized values stay off. */
static inline bool AtaDiskDmaEnvEnabled(const char *e)
{
	return e ? (e[0] == '1' && e[1] == '\0') : (ATA_DISK_DMA_DEFAULT != 0);
}
extern bool AtaDiskDmaRequested(void);
extern void AtaSetDiskDma(AtaDevice *d, bool on);
extern int AtaDiskDmaActive(const AtaDevice *d);
extern int AtaDiskDmaRead(AtaDevice *d, uint8_t *dst, uint32_t len, uint32_t *moved);
extern int AtaDiskDmaWrite(AtaDevice *d, const uint8_t *src, uint32_t len, uint32_t *moved);
extern bool AtaHasInFlightDMA(const AtaDevice *d);

// MMIODevice trampolines (opaque = AtaDevice*; addr = absolute guest address).
extern uint64_t AtaRead(void *opaque, uint32_t addr, unsigned size);
extern void AtaWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value);

// Return-and-clear the pending one-shot warning (static string), or NULL.
extern const char *AtaTakePendingWarning(AtaDevice *d);

// Format telemetry into the caller's buffer (snprintf; no FILE*).  Safe threads only.
extern size_t AtaFormatStats(const AtaDevice *d, char *buf, size_t buflen);

/* #2524 live error receipt for the ATA disk, the [ATA-ERR] twin of
 * AtapiErrReceiptCounters (same rate limit, StorageErrReceipt). Process-wide:
 * device backend read/write failures plus host short/failed reads in the file
 * backend. Totals are appended to the [ATA] exit summary. */
struct AtaErrReceiptCounters {
	uint64_t read_errors;        // device: backend read_sector returned failure
	uint64_t write_errors;       // device: backend write_sector failed / past end
	uint64_t host_read_fails;    // file backend: pread() < 0
	uint64_t short_reads;        // file backend: pread() returned < 512 bytes
	uint64_t short_zero_bytes;   // bytes zero-filled by those short reads
	uint64_t suppressed;         // events counted but not printed (rate limit)
	/* #2524 follow-up (append-only). srst counts every guest SRST edge on
	 * Device Control; srst_after_io only those that land after the channel
	 * moved data since the previous SRST (the ATA Manager recovery shape).
	 * data_aborts counts READ/WRITE SECTORS refused for a medium/geometry
	 * reason (not an unsupported opcode, which stays in bad_cmd). */
	uint64_t srst;
	uint64_t srst_after_io;
	uint64_t data_aborts;
	/* #2524 witness holes (append-only). abandons counts a Command write that
	 * lands while a medium-data transfer is still pending (READ/WRITE SECTORS
	 * data left, a PACKET CDB half-sent, or a packet READ/WRITE data phase).
	 * unsupported_after_io counts commands refused as unsupported (ABRT) after
	 * the channel has moved data; init-time refusals are not counted here. */
	uint64_t abandons;
	uint64_t unsupported_after_io;
	/* Routine refusals kept out of unsupported_after_io (counted at every
	 * occurrence, before or after I/O): SET FEATURES (0xEF) on either device,
	 * and IDENTIFY DEVICE (0xEC) on the packet device. */
	uint64_t setfeatures_refused;
	uint64_t identify_on_packet_refused;
	/* #2604/#2524 (append-only): a Status read cleared an asserted INTRQ
	 * before the OpenPIC had IACKed it. See AtaSetIRQAckProbe. */
	uint64_t irq_cleared_before_iack;
	uint64_t nien_lowered;   // #2604: nIEN set while INTRQ asserted (observation only)
	uint64_t sleep_aborts;   // #2524: a command aborted because its device was in SLEEP
};
extern void AtaErrReceiptSnapshot(AtaErrReceiptCounters *out);

/* #2604/#2524 irq-cleared-before-iack receipt.
 *
 * WHY. The channel has one irq_pending/irq_asserted, and a Status read clears
 * it whichever device is selected. OpenPIC source 0x0d is level-sensitive, so
 * a Status read that lands between our synchronous INTRQ raise and the
 * guest's IACK drops the line and the completion interrupt is never taken.
 * That is the suspected mechanism of the #2604 early-boot hang and the #2524
 * installer read failures, and before this receipt it left no trace.
 *
 * HOW. The machine layer cannot see the PIC, so the host registers a probe
 * that returns the IDE0 source's raise and IACK counts and the last
 * dispatched guest block PC. On each rising edge of the line the device
 * samples the IACK count; a Status read that clears a still-asserted line
 * while that count has not moved prints one rate-limited
 *   [ATA-ERR] irq-cleared-before-iack dev=.. pending_owner=.. ...
 * line and bumps irq_cleared_before_iack. We compare against the count at
 * OUR raise, not the raw `raises - iacks > 0`, because one swallowed raise
 * leaves that raw difference at >= 1 forever and every later ISR Status read
 * would then print.
 *
 * WHAT IT DOES NOT ESTABLISH. That the guest needed that interrupt: a driver
 * polling Status with interrupts masked at the CPU consumes its completion
 * this way legitimately. Any other driver of source 0x0d (the standalone
 * ATAPI model) also moves the IACK count, so with both models on, an IACK
 * for the other one hides a swallow here. No probe registered (unit tests
 * without one, a boot without the OpenPIC) means no receipt: UNMEASURED,
 * not zero. pc= is a guest PC whose kind is printed beside it (pc_kind=):
 * `block` is the last dispatched JIT block entry, not the instruction; `arch`
 * is the CPU's architectural PC, which the JIT may only update at block
 * boundaries. Neither is the exact Status-read instruction. */
typedef bool (*AtaIRQAckProbeFn)(uint64_t *src_raises, uint64_t *src_iacks, uint32_t *pc,
                                 const char **pc_kind);
extern void AtaSetIRQAckProbe(AtaIRQAckProbeFn fn);
enum { ATA_IRQ_OWNER_UNKNOWN = 0, ATA_IRQ_OWNER_DISK = 1, ATA_IRQ_OWNER_CD = 2 };
extern void AtaErrReceiptResetForTest(void);

// -------------------------------------------------------------------------------
// File-backed backend (prod).  Opens `path` read-write (falls back to read-only),
// caches a raw fd, derives total_sectors from the file size.  Returns 0 on success
// and fills *out; -1 on failure.  A read-write open also takes an exclusive flock(2):
// if another open holds the image it returns ATA_BACKEND_IN_USE and prints nothing (the
// caller, AtaImageOpenOrQuit, says who), and it never falls back to read-only.
// Uses pread/pwrite (no stdio, no malloc on the bus
// path).  The unit test does NOT use this — it backs the device with an in-memory
// buffer — so the transport is proven with no file I/O.
#define ATA_BACKEND_IN_USE (-2)
extern int AtaBackendOpenFile(const char *path, AtaBackend *out);
extern void AtaBackendCloseFile(AtaBackend *b);
extern bool AtaBackendFlushFile(const AtaBackend *b);
extern bool AtaBackendOverlayActive(const AtaBackend *b);
extern void AtaBackendDisarmOverlay(AtaBackend *b);
extern bool AtaBackendArmTestOverlay(AtaBackend *b, const uint8_t *sectors, unsigned overlay_end);

struct AtaBackendProfileSnapshot {
	bool clock_valid;
	uint64_t read_calls, write_calls;
	uint64_t read_bytes, write_bytes;
	uint64_t read_ns, write_ns;
	uint64_t sequential_reads, sequential_writes;
};

/* Capture the file backend's observation-only counters. False means this is
 * not a production file backend or NS_STORAGE_IO_PROFILE was not armed; callers
 * must preserve that distinction instead of reporting an invented zero cost. */
extern bool AtaBackendCaptureProfile(
	const AtaBackend *b, AtaBackendProfileSnapshot *out);

#endif
