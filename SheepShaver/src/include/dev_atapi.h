/*
 *  dev_atapi.h - Native PIO ATAPI (SCSI-over-PACKET) MMIO transport (#367).
 *
 *  #446 traced a real installer-CD boot hang to a specific, quantified gap: the CD's
 *  `Apple_Driver43_CD` partition-map entry addresses its driver blob in 2048-byte CD
 *  blocks (the standard real-hardware convention for CD driver partitions — confirmed
 *  present, byte-for-byte identical, in the ORIGINAL unmodified commercial installer
 *  ISO, so this is not a quirk of our tooling). Wrapping a CD image as a plain ATA hard
 *  disk (dev_ata.cpp, 512-byte sectors, no CD-block scaling) makes the ROM's
 *  driver-loader read the wrong bytes — this device exists so a CD image is served
 *  through the REAL transport its own partition map expects: ATAPI PACKET commands
 *  over 2048-byte logical blocks. See:
 *  docs/planning/newsheep/2026-07-28-446-installer-boot-ata-irq-storm.md.
 *
 *  Scope (per #367's own guidance: "the census defines the minimum device model. Do
 *  not start from a speculative 'complete SCSI CD-ROM' implementation."): a minimal,
 *  spec-conformant ATAPI CD-ROM covering exactly what a Mac ROM driver needs to probe
 *  the device, load its own boot-time driver, and mount a bootable HFS volume:
 *  TEST UNIT READY, REQUEST SENSE, INQUIRY, READ CAPACITY(10), READ(10),
 *  MODE SENSE(10) (minimal — write-protect status only),
 *  PREVENT/ALLOW MEDIUM REMOVAL, and START STOP UNIT eject. Anything else
 *  returns CHECK CONDITION /
 *  ILLEGAL REQUEST via REQUEST SENSE, matching real-hardware "unsupported command"
 *  behavior rather than silently succeeding or crashing.
 *
 *  ATAPI signature (ATA-4/6 spec, MEASURED against every real ATAPI implementation):
 *  after both hardware reset and a DEVCTRL software reset, SectorCount=0x01,
 *  LBA_LOW=0x01, LBA_MID=0x14, LBA_HIGH=0xEB — the exact bytes a driver checks to
 *  distinguish an ATAPI device from a plain ATA hard disk before issuing PACKET(0xA0).
 *
 *  PACKET command protocol (ATA-4/6 §9, PIO-only — no DMA modeled, matching dev_ata's
 *  own synchronous-PIO house style): host writes Features (DMA bit — rejected, PIO
 *  forced) + ByteCountLow/High (the host's max per-DRQ-block transfer size) +
 *  Device (drive select), then Command=0xA0. Device asserts DRQ with
 *  InterruptReason C/D=1 (Command), I/O=0 (host->device) for the CDB phase — the
 *  host writes 12 bytes (6 words) via the Data port. The device then executes the
 *  SCSI command: no-data commands (TEST UNIT READY, START STOP UNIT, PREVENT/ALLOW)
 *  go straight to the status phase; data-in commands (INQUIRY, REQUEST SENSE,
 *  READ CAPACITY, READ(10), MODE SENSE) assert DRQ with C/D=0, I/O=1 and raise INTRQ,
 *  serving up to ByteCount bytes per DRQ block (chained across blocks for transfers
 *  larger than the host's declared limit — real multi-block READ(10) transfers of
 *  many 2048-byte sectors go through repeated blocks exactly like this). The final
 *  status phase (C/D=1, I/O=1) reports GOOD or CHECK CONDITION (with sense data then
 *  available via REQUEST SENSE) and raises INTRQ.
 *
 *  #958 adds a deliberately default-off direct-access identity over this same
 *  transport. It uses 512-byte blocks and WRITE(10) DATA OUT, but offline command
 *  conformance is not treated as proof that Mac OS discovered or mounted a Zip.
 *
 *  House rules (matching dev_ata.h MACHINE-LAYER-PLAN §2g): the register read/write
 *  trampolines take NO malloc and NO stdio (warnings are latched — the VIA/dev_ata
 *  idiom). The unit test backs the device with an in-memory buffer, so the protocol
 *  is proven WITHOUT any file I/O or a boot. Telemetry fields live at the end of the
 *  struct; append any future fields LAST (struct-layout rule).
 *
 *  Bus placement (NOT YET WIRED — see main_unix.cpp integration note): a real Core99
 *  ATA channel is ONE taskfile aperture shared by two drives (DRV-bit-selected,
 *  wired-OR shared INTRQ — see dev_ata.cpp's own `AtaUnit`/`active_backend()`-style
 *  seam, draft PR #449). This device is deliberately self-contained and independently
 *  testable so it doesn't depend on or conflict with that in-flight work; final
 *  bus-sharing wiring (CD as device 0, hard disk as device 1, one shared aperture) is
 *  a follow-up integration decision once #449 lands.
 */

#ifndef DEV_ATAPI_H
#define DEV_ATAPI_H

#include <stddef.h>
#include <stdint.h>

// Aperture placeholder (own region until the shared-bus integration decision above
// is made). Same taskfile register layout as dev_ata.h so it can be re-based onto
// the shared ata-3 aperture (0xF3020000) with no protocol-layer changes.
#define ATAPI_CORE99_BASE   0xF3021000u
#define ATAPI_REGION_SPAN   0x00000200u

// Env knobs (default-OFF machine model, wired in Unix/main_unix.cpp):
//   NS_M18_DEV_ATAPI=1              register dev_atapi on the bus
//   NS_M18_ATAPI_IMAGE=/path/to.iso back it with this CD image (2048-byte blocks)
//   NS_ATAPI_PACING=1               opt-in virtual-clock optical read pacing (default OFF, 0 delay)
#define ATAPI_ENV_GATE   "NS_M18_DEV_ATAPI"
#define ATAPI_ENV_IMAGE  "NS_M18_ATAPI_IMAGE"
#define ATAPI_ENV_PACING "NS_ATAPI_PACING"

// Default opt-in optical pacing parameters when NS_ATAPI_PACING=1 (~52x CD + 20 ms seek).
// Clean-room behavioral inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
// (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
// src/scsi.c L13-24, 424-425, 478-485, GPL-2.0-or-later).
#define ATAPI_DEFAULT_PACING_NS_PER_BLOCK 256410u
#define ATAPI_DEFAULT_PACING_SEEK_NS      20000000u

// Taskfile register offsets — IDENTICAL layout to dev_ata.h (regnum x 0x10); several
// are reinterpreted per the ATA-4/6 PACKET-command register model (ATA-4/6 §9 Table
// "PACKET Command feature set register usage" — ByteCount lives at the LBA_MID/
// LBA_HIGH offsets, NOT LBA_LOW/LBA_MID; LBA_LOW's offset is simply unused, fixed at
// the signature byte 0x01).
#define ATAPI_REG_DATA        0x00u
#define ATAPI_REG_ERROR       0x10u   // read: sense-key(hi nibble)/ILI/EOM; write: Features
#define ATAPI_REG_FEATURES    0x10u
#define ATAPI_REG_INTRREASON  0x20u   // read: C/D, I/O, REL bits; write: SectorCount (unused)
#define ATAPI_REG_UNUSED_SIG  0x30u   // fixed signature byte 0x01 (was LBA_LOW)
#define ATAPI_REG_BYTECNT_LOW  0x40u  // was LBA_MID
#define ATAPI_REG_BYTECNT_HIGH 0x50u  // was LBA_HIGH
#define ATAPI_REG_DEVICE      0x60u
#define ATAPI_REG_STATUS      0x70u   // read
#define ATAPI_REG_COMMAND     0x70u   // write
#define ATAPI_REG_ALTSTATUS   0x160u  // read
#define ATAPI_REG_DEVCTRL     0x160u  // write

// Status register bits (bit0 is CHK, not ERR, in ATAPI — same position as dev_ata.h's
// ATA_SR_ERR; kept as a distinct name so callers don't conflate the two protocols).
#define ATAPI_SR_BSY   0x80u
#define ATAPI_SR_DRDY  0x40u
#define ATAPI_SR_DF    0x20u
#define ATAPI_SR_DSC   0x10u
#define ATAPI_SR_DRQ   0x08u
#define ATAPI_SR_CHK   0x01u

// Interrupt Reason register bits (taskfile offset 0x20 in PACKET mode).
#define ATAPI_IR_CD   0x01u   // 1 = Command/CDB phase, 0 = Data phase
#define ATAPI_IR_IO   0x02u   // 1 = device->host (data-in / status), 0 = host->device
#define ATAPI_IR_REL  0x04u   // release (bus release) — not modeled, always 0

// Device/Head register bits (identical to dev_ata.h).
#define ATAPI_DEV_DRV  0x10u

// DevControl bits (identical to dev_ata.h).
#define ATAPI_DC_SRST  0x04u
#define ATAPI_DC_NIEN  0x02u

// Commands (taskfile Command register, offset 0x70).
#define ATAPI_CMD_PACKET             0xA0u
#define ATAPI_CMD_IDENTIFY_PACKET    0xA1u

// SCSI CDB opcodes implemented (the minimal set — see file header scope note).
#define ATAPI_SCSI_TEST_UNIT_READY     0x00u
#define ATAPI_SCSI_REQUEST_SENSE       0x03u
#define ATAPI_SCSI_INQUIRY             0x12u
#define ATAPI_SCSI_MODE_SENSE_6        0x1Au
#define ATAPI_SCSI_START_STOP_UNIT     0x1Bu
#define ATAPI_SCSI_PREVENT_ALLOW       0x1Eu
#define ATAPI_SCSI_READ_CAPACITY_10    0x25u
#define ATAPI_SCSI_READ_CAPACITY       ATAPI_SCSI_READ_CAPACITY_10
#define ATAPI_SCSI_READ_10             0x28u
#define ATAPI_SCSI_WRITE_10            0x2Au
#define ATAPI_SCSI_READ_12             0xA8u   // #367: 32-bit transfer length (vs READ(10)'s 16-bit)
#define ATAPI_SCSI_MODE_SENSE_10       0x5Au
#define ATAPI_SCSI_READ_TOC            0x43u   // #367: TOC/PMA/ATIP, format 0 (normal TOC) only

// SCSI sense keys (REQUEST SENSE byte 2, lower nibble).
#define ATAPI_SK_NO_SENSE        0x0u
#define ATAPI_SK_NOT_READY       0x2u
#define ATAPI_SK_ILLEGAL_REQUEST 0x5u
#define ATAPI_SK_UNIT_ATTENTION  0x6u
#define ATAPI_SK_DATA_PROTECT    0x7u

#define ATAPI_BLOCK_SIZE  2048u   // CD-ROM logical block size (Mode 1 data)
#define ATAPI_ZIP_BLOCK_SIZE 512u // direct-access Zip media use disk sectors
#define ATAPI_CDB_LEN     12u     // 12-byte CDB (no 16-byte CDBs modeled)
#define ATAPI_MAX_DRQ_BLOCK 65534u  // largest single PIO data-in block we'll build

// Backend: a pluggable 2048-byte block source. Mirrors dev_ata.h's AtaBackend shape
// (read-only — no CD write support modeled; real CD-ROMs in this role are read-only).
typedef int (*AtapiReadBlockFn)(void *opaque, uint64_t lba, uint8_t *buf2048);
typedef int (*AtapiWriteBlockFn)(void *opaque, uint64_t lba, const uint8_t *buf);
typedef void (*AtapiIRQOutputFn)(void *opaque, bool asserted);
typedef uint64_t (*AtapiClockNowNsFn)(void *opaque);

struct AtapiBackend {
	void             *opaque;
	AtapiReadBlockFn  read_block;
	uint64_t          total_blocks;   // drives READ CAPACITY + LBA bounds
	/* Appended so historical three-field aggregate initializers remain CD-ROM
	 * backends. Zero block_size deliberately retains the established 2048-byte
	 * contract; only an explicitly typed direct-access backend uses 512. */
	AtapiWriteBlockFn write_block;
	uint32_t          block_size;
	uint8_t           writable;
};

enum AtapiPeripheralType {
	ATAPI_PERIPHERAL_DIRECT_ACCESS = 0x00,
	ATAPI_PERIPHERAL_CDROM = 0x05
};

class DeviceStateWriter;
class DeviceStateReader;

struct AtapiDevice {
	uint32_t base;
	AtapiBackend backend;
	uint8_t present;                  // 1 => backend bound (image attached)

	// --- live taskfile registers (raw readback storage) ---
	uint8_t  error;                   // sense-key<<4 | ILI/EOM on CHECK CONDITION
	uint8_t  features;
	uint8_t  intr_reason;             // C/D, I/O, REL
	uint16_t byte_count_limit;        // live taskfile ByteCount (host max before PACKET, phase actual during DRQ)
	uint8_t  device;                  // drive-select
	uint8_t  status;
	uint8_t  devctrl;

	// --- CDB collection state ---
	uint8_t  cdb[ATAPI_CDB_LEN];
	uint32_t cdb_idx;                 // bytes of the 12-byte CDB received so far
	uint8_t  awaiting_cdb;            // 1 = PACKET issued, collecting the CDB

	// --- PIO data FIFO (data-in or WRITE(10) data-out phase) ---
	uint8_t  buf[ATAPI_MAX_DRQ_BLOCK];
	uint32_t data_idx;                // byte cursor into buf (current DRQ block)
	uint32_t data_len;                // valid bytes in buf (0 when idle)
	uint32_t bytes_remaining;         // total data-in bytes left across ALL blocks
	uint8_t  xfer_active;             // 1 = mid data-in transfer (may span blocks)

	// --- REQUEST SENSE state (latched from the last CHECK CONDITION) ---
	uint8_t  sense_key;
	uint8_t  sense_asc;                // additional sense code
	uint8_t  sense_ascq;
	uint8_t  unit_attention;          // next ordinary command reports media changed
	uint8_t  prevent_removal;         // PREVENT/ALLOW state
	uint64_t media_generation;        // host/guest insert/eject transitions
	uint64_t guest_ejects;

	// --- READ(10) continuation state ---
	uint64_t cur_lba;
	uint32_t blocks_left;

	// --- telemetry (capture-only) ---
	uint64_t reads, writes;
	uint64_t packet_cmds, identify_cmds, bad_cdbs, backend_errors;
	uint8_t  last_bad_opcode;   // most recent unsupported SCSI CDB byte 0 (diagnostic)
	uint64_t test_unit_ready_cmds, inquiry_cmds, read_capacity_cmds, read10_cmds, read12_cmds;
	uint64_t request_sense_cmds, mode_sense_cmds, start_stop_cmds, prevent_allow_cmds;
	uint64_t read_toc_cmds;
	uint64_t blocks_read;
	uint8_t  last_start_stop_control;

	// warning latch (VIA idiom: one pending at a time; taking it re-arms)
	uint8_t  warned;
	const char *warn_what;

	// --- ATAPI INTRQ output (bound after reset) ---
	uint8_t irq_pending;
	uint8_t irq_asserted;
	AtapiIRQOutputFn irq_fn;
	void *irq_opaque;
	uint64_t irq_raises, irq_lowers;

	// Host-programmed maximum for one PACKET data phase.  The live ByteCount
	// registers above are overwritten by the device with each phase's ACTUAL
	// transfer size, so the request limit must be retained separately while a
	// multi-phase command is active (ATA PACKET protocol; QEMU oracle-backed).
	uint16_t host_byte_count_limit;

	/* Identity survives an empty cartridge. Otherwise discovery would see a
	 * different class depending on insertion state, unlike real packet drives. */
	uint8_t peripheral_type;
	uint32_t logical_block_size;
	uint8_t data_out_active;
	uint64_t blocks_written;
	uint64_t write10_cmds;
	/* #2524: CHECK CONDITIONs outside the benign set (see is_benign_check in
	 * dev_atapi.cpp). Counted for the exit summary; the first few also print a
	 * live [ATAPI-ERR] line so a killed run cannot lose them. */
	uint64_t nonbenign_checks;
	/* #2524 packet DMA (NS_M18_ATAPI_DMA default on, =0 rolls back; see dev_ata.h).
	 * dma_capable advertises Multiword DMA 0-2 in IDENTIFY PACKET for the CD
	 * identity only. dma_mode is set by the shared taskfile for one PACKET
	 * command whose Features bit 0 asked for DMA: its data-in phases then raise
	 * no INTRQ and ignore the byte count limit (QEMU validate_bcl), and the
	 * bytes leave only through AtapiDmaRead. The status phase still interrupts. */
	uint8_t  dma_capable;
	uint8_t  dma_mode;
	uint8_t  mwdma_selected;          // 0 = none; else 1 + mode from SET FEATURES 0x03
	uint64_t dma_cmds;
	uint64_t dma_bytes;
	// Opt-in virtual-clock ATAPI DMA read pacing (NS_ATAPI_PACING, default OFF).
	uint8_t           pacing_enabled;
	uint8_t           pacing_has_last_lba;
	uint32_t          pacing_ns_per_block;
	uint32_t          pacing_seek_ns;
	uint64_t          pacing_last_lba;
	uint64_t          pacing_ready_ns;
	uint64_t          pacing_stalls;
	AtapiClockNowNsFn pacing_clock_fn;
	void             *pacing_clock_opaque;
	// (append any future fields HERE, last)

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r);
};

// Power-on reset: zeroes everything, sets base + backend, applies the ATAPI signature
// (SectorCount=1, LBA_LOW=1, LBA_MID=0x14, LBA_HIGH=0xEB). Bind the backend BEFORE
// reset via this call (NULL => device present on the bus but no medium — matches a
// real ATAPI drive with no disc inserted for NOT READY responses).
extern void AtapiReset(AtapiDevice *d, uint32_t base, const AtapiBackend *backend);
extern void AtapiConfigureZip(AtapiDevice *d);

// Bind the device's INTRQ output after AtapiReset (reset clears it).
extern void AtapiBindIRQOutput(AtapiDevice *d, AtapiIRQOutputFn fn, void *opaque);

// Change only the removable medium while preserving the packet drive identity,
// IRQ binding, and telemetry. The caller must serialize this against MMIO access.
// A non-NULL backend inserts/replaces media; NULL ejects it. The next ordinary
// command reports UNIT ATTENTION / MEDIUM MAY HAVE CHANGED.
extern void AtapiSetMedia(AtapiDevice *d, const AtapiBackend *backend);

// MMIODevice trampolines (opaque = AtapiDevice*; addr = absolute guest address).
extern uint64_t AtapiRead(void *opaque, uint32_t addr, unsigned size);
extern void AtapiWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value);

// Return-and-clear the pending one-shot warning (static string), or NULL.
extern const char *AtapiTakePendingWarning(AtapiDevice *d);

// Format telemetry into the caller's buffer (snprintf; no FILE*).
extern size_t AtapiFormatStats(const AtapiDevice *d, char *buf, size_t buflen);

// -------------------------------------------------------------------------------
// File-backed backends (prod). The established CD entry opens read-only at 2048
// bytes/block. The explicit Zip entry uses 512 and may open read/write. Both cache
// a raw fd and use positional I/O without allocation on the bus path.
extern int AtapiBackendOpenFile(const char *path, AtapiBackend *out);
extern int AtapiBackendOpenZipFile(const char *path, bool writable, AtapiBackend *out);
extern void AtapiBackendCloseFile(AtapiBackend *b);
extern bool AtapiBackendFlushFile(const AtapiBackend *b);

struct AtapiBackendProfileSnapshot {
	bool clock_valid;
	uint64_t read_calls, read_bytes, read_ns, sequential_reads;
};

/* See AtaBackendCaptureProfile: absence is UNKNOWN, not evidence of no host
 * optical I/O. The snapshot reads counters only and never touches the medium. */
extern bool AtapiBackendCaptureProfile(
	const AtapiBackend *b, AtapiBackendProfileSnapshot *out);

/* #2524 live error receipt. Process-wide counters for the default-on
 * [ATAPI-ERR] lines: device read/write backend failures, non-benign CHECK
 * CONDITIONs, and host-side short/failed reads in the file backend. The first
 * ATAPI_ERR_RECEIPT_FIRST_N events of each class print immediately (write(2),
 * unbuffered); later ones are only counted. Process-wide because a media swap
 * replaces the backend object and must not erase evidence of an earlier error. */
#define ATAPI_ERR_RECEIPT_FIRST_N 3u
struct AtapiErrReceiptCounters {
	uint64_t read_errors;        // device: backend read_block returned failure
	uint64_t write_errors;       // device: backend write_block returned failure
	uint64_t checks;             // device: non-benign CHECK CONDITION (all devices)
	uint64_t host_read_fails;    // file backend: pread() < 0
	uint64_t short_reads;        // file backend: pread() returned < one block
	uint64_t short_zero_bytes;   // bytes zero-filled by those short reads
	uint64_t suppressed;         // events counted but not printed (rate limit)
};
extern void AtapiErrReceiptSnapshot(AtapiErrReceiptCounters *out);
extern void AtapiErrReceiptResetForTest(void);
/* The shared rate-limited emitter (also used by dev_ata.cpp's [ATA-ERR]). Prints
 * fmt as one line on fd 2 while *printed < FIRST_N, then one suppression note
 * naming `cls`, then only bumps *suppressed. Error paths only. */
extern void StorageErrReceipt(uint64_t *printed, uint64_t *suppressed, const char *tag,
                              const char *cls, const char *fmt, ...)
#if defined(__GNUC__)
	__attribute__((format(printf, 5, 6)))
#endif
	;

// Compatibility bridge for the in-flight shared-ATA seam. These delegate to the
// canonical taskfile transport above; they do not define a second ATAPI model.
extern void AtapiReset(AtapiDevice *d, const AtapiBackend *backend);
extern int AtapiExecutePacket(AtapiDevice *d, const uint8_t cdb[ATAPI_CDB_LEN]);
extern uint16_t AtapiReadWord(AtapiDevice *d);
extern int AtapiDataReady(const AtapiDevice *d);
extern void AtapiBuildIdentifyPacket(uint8_t out[512]);
extern void AtapiBuildIdentifyPacketForDevice(const AtapiDevice *d, uint8_t out[512]);
// #2524: move up to `len` data-in bytes of a DMA-mode PACKET command into `dst`
// (the DBDMA INPUT side). Advances across DRQ blocks exactly like Data-port
// reads, entering the status phase (with INTRQ) after the last byte. Returns
// the bytes moved; 0 when no DMA data-in phase is active.
extern uint32_t AtapiDmaRead(AtapiDevice *d, uint8_t *dst, uint32_t len);
extern bool AtapiHasInFlightDMA(const AtapiDevice *d);
// Opt-in NS_ATAPI_PACING virtual-clock hooks (default OFF, 0 delay).
extern void AtapiBindPacingClock(AtapiDevice *d, AtapiClockNowNsFn clock_fn, void *opaque);
extern void AtapiSetPacing(AtapiDevice *d, bool enabled, uint32_t ns_per_block, uint32_t seek_ns);
extern void AtapiReloadPacingFromEnv(AtapiDevice *d);
extern bool AtapiDmaTransferReady(const AtapiDevice *d);
extern uint64_t AtapiPacingDeadlineNs(const AtapiDevice *d);
extern bool AtapiServicePacing(AtapiDevice *d);

#endif
