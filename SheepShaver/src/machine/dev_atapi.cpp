/*
 *  dev_atapi.cpp - Native PIO ATAPI (SCSI-over-PACKET) MMIO transport implementation.
 *
 *  Protocol: MEASURED against the ATA-4/6 spec's PACKET Command feature set (the
 *  universal, hardware-independent ATAPI contract every real CD-ROM/driver pair
 *  implements) — not a port of any donor emulator's ATAPI model. See dev_atapi.h for
 *  the full spec header, scope, and #367/#446 motivation.
 *
 *  Opt-in virtual-clock pacing (NS_ATAPI_PACING, default OFF):
 *  Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 *  (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 *  src/scsi.c L13-24, 424-425, 478-485, GPL-2.0-or-later) for virtual-time
 *  optical transfer + seek latency gating via ATA_DMA_NOT_READY -> DBDMA_XFER_NOT_READY.
 *  Implemented independently against SheepStation's AtapiDevice / AtaDevice / DBDMA contracts.
 */

#include "dev_atapi.h"
#include "device_state_codec.h"
#include "machine_profile.h"
#include "ns_diagnostics_gate.h"

#include <stdio.h>    // snprintf — formatters + #2524 receipt (write(2), see below)
#include <stdarg.h>   // #2524 receipt formatter
#include <errno.h>    // #2524 host-read-fail receipt
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <fcntl.h>    // file backend: open
#include <unistd.h>   // file backend: pread/close/lseek

// ---------------------------------------------------------------------------
// Warning latch (one pending at a time; taking it re-arms — dev_ata/VIA idiom)

static void latch_warn(AtapiDevice *d, const char *what)
{
	d->warned = 1;
	if (!d->warn_what)
		d->warn_what = what;
}

const char *AtapiTakePendingWarning(AtapiDevice *d)
{
	const char *w = d->warn_what;
	d->warn_what = NULL;
	return w;
}

// ---------------------------------------------------------------------------
// #2524 live error receipt (default on, error paths only)
//
// Why: before #2524 every ATAPI error count (berr, sense) printed only in the
// teardown summary. The golden install run that hit "Problems were encountered
// reading the source file" was killed while stuck, so its counts were UNPRINTED,
// not zero, and nobody could tell whether the emulated CD ever failed a read.
// These lines print the moment an error is produced, so "no [ATAPI-ERR] line"
// in a log that reached the copy phase now means "no such event" even when
// the process is killed later.
//
// How: snprintf into a stack buffer, then write(2) to fd 2. write() is
// unbuffered and async-signal-safe, which matters because MMIO accesses can be
// dispatched from a fault handler; stdio's lock could deadlock there, and a
// buffered line could be lost to SIGKILL. Only integer conversions are used.
//
// Bounds: the first ATAPI_ERR_RECEIPT_FIRST_N events of each class print, one
// further line announces suppression, and the rest are only counted (the exit
// summary carries the totals). The success path pays only the branches that
// already existed (a failed/short read test); nothing here runs per block.
//
// What it does NOT establish: a receipt names an emulator-side event. It does
// not say the guest acted on it, and silence does not cover guest-side causes
// (installer buffers, target-volume errors, JIT faults). Counters are plain
// uint64_t: bus callbacks are serialized by the emulator (see the file-backend
// note below), so they do not pay for atomics.

static AtapiErrReceiptCounters s_err_receipt;
static uint64_t s_err_printed_read, s_err_printed_write, s_err_printed_check,
                s_err_printed_host_fail, s_err_printed_short;

static void storage_err_receipt_v(uint64_t *printed, uint64_t *suppressed,
                                   const char *tag, const char *cls,
                                   const char *fmt, va_list ap)
{
	if (*printed > ATAPI_ERR_RECEIPT_FIRST_N) {
		(*suppressed)++;
		return;
	}
	char line[256];
	int n;
	if (*printed == ATAPI_ERR_RECEIPT_FIRST_N) {
		n = snprintf(line, sizeof(line),
		             "%s further %s receipts suppressed after %u; "
		             "totals are in the exit summary\n",
		             tag, cls, (unsigned)ATAPI_ERR_RECEIPT_FIRST_N);
		(*suppressed)++;
	} else {
		n = vsnprintf(line, sizeof(line) - 1, fmt, ap);
		if (n < 0) return;
		if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
		line[n++] = '\n';
	}
	(*printed)++;
	if (n <= 0) return;
	if (n > (int)sizeof(line)) n = (int)sizeof(line);
	ssize_t ignored = write(2, line, (size_t)n);
	(void)ignored;
}

// Shared with dev_ata.cpp so ATA and ATAPI receipts have one rate-limit rule.
void StorageErrReceipt(uint64_t *printed, uint64_t *suppressed, const char *tag,
                       const char *cls, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	storage_err_receipt_v(printed, suppressed, tag, cls, fmt, ap);
	va_end(ap);
}

// Print (or count as suppressed) one ATAPI event of a class. `printed` is the
// class's private line counter; it stops at FIRST_N + 1 (the suppression note).
static void err_receipt(uint64_t *printed, const char *cls, const char *fmt, ...)
#if defined(__GNUC__)
	__attribute__((format(printf, 3, 4)))
#endif
	;
static void err_receipt(uint64_t *printed, const char *cls, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	storage_err_receipt_v(printed, &s_err_receipt.suppressed, "[ATAPI-ERR]", cls, fmt, ap);
	va_end(ap);
}

void AtapiErrReceiptSnapshot(AtapiErrReceiptCounters *out)
{
	if (out) *out = s_err_receipt;
}

void AtapiErrReceiptResetForTest(void)
{
	memset(&s_err_receipt, 0, sizeof(s_err_receipt));
	s_err_printed_read = s_err_printed_write = s_err_printed_check = 0;
	s_err_printed_host_fail = s_err_printed_short = 0;
}

// CHECK CONDITIONs every passing run produces, so a receipt would be noise:
//  - 6/28/00 UNIT ATTENTION, medium may have changed: the first ordinary
//    command after every insert (AtapiSetMedia) by design.
//  - 2/3A/00 NOT READY, medium not present: an empty removable drive is
//    polled throughout a boot.
//  - 5/20/00 INVALID COMMAND OPCODE for the MMC/DVD capability probes the
//    Mac OS driver sends and this device does not model: GET CONFIGURATION
//    (0x46; passing golden installs end with bad_cdb=5 last_bad_opcode=0x46),
//    READ DISC STRUCTURE (0xAD) and REPORT KEY (0xA4). The last two were
//    measured on a passing native-ATAPI 9.2.2 v02.28 boot to Finder
//    (2026-10-18, bad_cdb=2, opcodes 0xad then 0xa4). SET CD SPEED (0xBB)
//    joined in #2524: the installed 9.2.2 target sends it to the EMPTY drive
//    once per boot ([ATAPI-ERR] check opcode=0xbb sense=5/20/00 in every
//    passing golden target boot on 2026-10-19). This device models no speed
//    control, so it refuses 0xBB with or without a disc; the refusal is the
//    same capability-probe class as the three above. Any OTHER unsupported
//    opcode still prints: bad_cdb keeps only the LAST opcode, so an earlier
//    unexpected one would otherwise be invisible. This list says nothing about
//    whether the guest copes with the refusal; it only keeps the receipt quiet
//    for refusals every passing run makes.
// #2524 witness-hole fix: none of this applies to a medium data command
// (READ(10), READ(12), WRITE(10)). The two sense-only entries above were
// written for the polling commands that produce them (TEST UNIT READY after
// an insert, polls of an empty drive), but they matched any opcode, so a READ
// refused with UNIT ATTENTION or NOT READY in the middle of a copy (a host
// media swap, a guest eject) printed nothing. One narrow exception keeps an
// empty drive quiet: NOT READY to a data command on a device that has never
// moved a block in this process (a driver probing a drive that was empty from
// power-on, as on every installed-target boot). Once any block has moved, a
// refused data command prints. This predicate does NOT say the event matters
// to the guest; it only stops a mid-transfer refusal from being invisible.
static bool is_data_opcode(uint8_t op)
{
	return op == ATAPI_SCSI_READ_10 || op == ATAPI_SCSI_READ_12 || op == ATAPI_SCSI_WRITE_10;
}

static bool is_benign_check(const AtapiDevice *d, uint8_t sk, uint8_t asc, uint8_t ascq)
{
	if (is_data_opcode(d->cdb[0]))
		return sk == ATAPI_SK_NOT_READY && asc == 0x3A && ascq == 0x00 &&
		       d->blocks_read == 0 && d->blocks_written == 0;
	if (sk == ATAPI_SK_UNIT_ATTENTION && asc == 0x28 && ascq == 0x00) return true;
	if (sk == ATAPI_SK_NOT_READY && asc == 0x3A && ascq == 0x00) return true;
	if (sk == ATAPI_SK_ILLEGAL_REQUEST && asc == 0x20 && ascq == 0x00 &&
	    (d->cdb[0] == 0x46 || d->cdb[0] == 0xAD || d->cdb[0] == 0xA4 ||
	     d->cdb[0] == 0xBB)) return true;
	return false;
}

// ---------------------------------------------------------------------------
// Reset / IRQ plumbing

void AtapiReset(AtapiDevice *d, uint32_t base, const AtapiBackend *backend)
{
	memset(d, 0, sizeof(*d));
	d->base = base;
	if (backend) {
		d->backend = *backend;
		d->present = 1;
	}
	// ATA-4/6 ATAPI signature: SectorCount=1 (offset 0x20, our intr_reason field),
	// LBA_LOW=1 (offset 0x30, fixed — no stored field needed, see AtapiRead),
	// LBA_MID=0x14/LBA_HIGH=0xEB (offsets 0x40/0x50, our byte_count_limit field in
	// PACKET-mode register terms — see dev_atapi.h's register-offset comments).
	// #367 Task-0 finding (2026-07-29): this half of the signature was never set
	// here before, contradicting this file's own header comment — the guest's
	// driver-discovery reads it as an all-zero, non-ATAPI-looking signature and
	// abandons the device after the (correctly) aborted IDENTIFY DEVICE.
	d->status = ATAPI_SR_DRDY | ATAPI_SR_DSC;
	d->intr_reason = 1;
	d->byte_count_limit = 0x14u | ((uint16_t)0xEBu << 8);
	d->peripheral_type = ATAPI_PERIPHERAL_CDROM;
	d->logical_block_size = ATAPI_BLOCK_SIZE;
	AtapiReloadPacingFromEnv(d);
}

void AtapiBindPacingClock(AtapiDevice *d, AtapiClockNowNsFn clock_fn, void *opaque)
{
	if (!d) return;
	d->pacing_clock_fn = clock_fn;
	d->pacing_clock_opaque = opaque;
}

void AtapiSetPacing(AtapiDevice *d, bool enabled, uint32_t ns_per_block, uint32_t seek_ns)
{
	if (!d) return;
	d->pacing_enabled = enabled ? 1 : 0;
	d->pacing_ns_per_block = enabled ? ns_per_block : 0;
	d->pacing_seek_ns = enabled ? seek_ns : 0;
	d->pacing_ready_ns = 0;
	d->pacing_has_last_lba = 0;
}

void AtapiReloadPacingFromEnv(AtapiDevice *d)
{
	if (!d) return;
	static int printed = 0;
	const MachineSwitchPolicy policy = MachineAtapiPacingPolicy();
	const bool on = policy.enabled;
	const bool refused = (policy.source == MACHINE_SWITCH_REFUSED);
	if (!printed) {
		printed = 1;
		if (refused) {
			fprintf(stderr, "[ATAPI-PACING] REFUSED " ATAPI_ENV_PACING "=%s "
			        "(want unset, 0 or 1); pacing kept off\n", policy.raw_value);
		} else if (on) {
			fprintf(stderr, "[ATAPI-PACING] on " ATAPI_ENV_PACING "=%s: "
			        "ns_per_block=%u seek_ns=%u (virtual-clock DMA pacing)\n",
			        policy.raw_value, (unsigned)ATAPI_DEFAULT_PACING_NS_PER_BLOCK,
			        (unsigned)ATAPI_DEFAULT_PACING_SEEK_NS);
		}
	}
	AtapiSetPacing(d, on,
	               on ? ATAPI_DEFAULT_PACING_NS_PER_BLOCK : 0u,
	               on ? ATAPI_DEFAULT_PACING_SEEK_NS : 0u);
}

bool AtapiDmaTransferReady(const AtapiDevice *d)
{
	if (!d || !d->pacing_enabled || d->pacing_ready_ns == 0 || !d->pacing_clock_fn)
		return true;
	return d->pacing_clock_fn(d->pacing_clock_opaque) >= d->pacing_ready_ns;
}

uint64_t AtapiPacingDeadlineNs(const AtapiDevice *d)
{
	if (!d || !d->pacing_enabled || !d->dma_mode || !d->xfer_active ||
	    d->data_out_active || !d->pacing_clock_fn)
		return 0;
	return d->pacing_ready_ns;
}

bool AtapiServicePacing(AtapiDevice *d)
{
	if (!d || !d->pacing_enabled || d->pacing_ready_ns == 0)
		return false;
	if (!AtapiDmaTransferReady(d))
		return false;
	d->pacing_ready_ns = 0;
	return true;
}

void AtapiConfigureZip(AtapiDevice *d)
{
	if (!d) return;
	d->peripheral_type = ATAPI_PERIPHERAL_DIRECT_ACCESS;
	d->logical_block_size = ATAPI_ZIP_BLOCK_SIZE;
}

void AtapiBindIRQOutput(AtapiDevice *d, AtapiIRQOutputFn fn, void *opaque)
{
	d->irq_fn = fn;
	d->irq_opaque = opaque;
}

static void update_irq(AtapiDevice *d);
static void signal_irq(AtapiDevice *d);

void AtapiSetMedia(AtapiDevice *d, const AtapiBackend *backend)
{
	if (!d) return;
	d->backend = {};
	if (backend) d->backend = *backend;
	d->present = backend && backend->read_block;
	d->awaiting_cdb = 0;
	d->xfer_active = 0;
	d->data_idx = d->data_len = 0;
	d->bytes_remaining = 0;
	d->data_out_active = 0;
	d->pacing_ready_ns = 0;
	d->pacing_has_last_lba = 0;
	d->unit_attention = 1;
	d->sense_key = ATAPI_SK_UNIT_ATTENTION;
	d->sense_asc = 0x28;              // NOT READY TO READY CHANGE / MEDIUM MAY HAVE CHANGED
	d->sense_ascq = 0;
	d->media_generation++;
	// A host-side tray transition is asynchronous to the command stream. QEMU's
	// IDE CD change callback likewise latches the media event and asserts the bus
	// IRQ; without that edge Mac OS can leave a mounted Finder volume cached even
	// though a later explicit poll would observe this UNIT ATTENTION.
	signal_irq(d);
}

static void update_irq(AtapiDevice *d)
{
	const bool asserted = d->irq_pending && !(d->devctrl & ATAPI_DC_NIEN);
	if ((bool)d->irq_asserted == asserted)
		return;
	d->irq_asserted = asserted ? 1 : 0;
	if (asserted)
		d->irq_raises++;
	else
		d->irq_lowers++;
	if (d->irq_fn)
		d->irq_fn(d->irq_opaque, asserted);
}

static void signal_irq(AtapiDevice *d)
{
	d->irq_pending = 1;
	update_irq(d);
}

static void clear_irq(AtapiDevice *d)
{
	d->irq_pending = 0;
	update_irq(d);
}

// ---------------------------------------------------------------------------
// Phase helpers (ATA-4/6 §9: CDB phase -> [data phase]* -> status phase)

// Enter the status phase: C/D=1, I/O=1, DRQ clear, BSY clear, raise INTRQ.
static void enter_status_phase(AtapiDevice *d, bool check_condition)
{
	d->awaiting_cdb = 0;
	d->xfer_active = 0;
	d->dma_mode = 0;   // #2524: DMA covers one PACKET command's data phase only
	d->data_out_active = 0;
	d->data_idx = d->data_len = 0;
	d->bytes_remaining = 0;
	d->pacing_ready_ns = 0;
	d->intr_reason = ATAPI_IR_IO | ATAPI_IR_CD;
	if (check_condition) {
		// QEMU's same-ROM oracle reports 0x41 here: a failed PACKET command
		// does not retain DSC or DRQ from the preceding phase.
		d->status = ATAPI_SR_DRDY | ATAPI_SR_CHK;
		d->error = (uint8_t)(d->sense_key << 4);
	} else {
		d->status = ATAPI_SR_DRDY | ATAPI_SR_DSC;
		d->error = 0;
	}
	signal_irq(d);
}

// Callers that already printed a more specific receipt (backend read/write
// failure) use this directly so one event yields one line.
static void set_check_condition_quiet(AtapiDevice *d, uint8_t sense_key, uint8_t asc,
                                      uint8_t ascq)
{
	d->sense_key = sense_key;
	d->sense_asc = asc;
	d->sense_ascq = ascq;
	enter_status_phase(d, true);
}

static void set_check_condition(AtapiDevice *d, uint8_t sense_key, uint8_t asc, uint8_t ascq)
{
	if (!is_benign_check(d, sense_key, asc, ascq)) {
		d->nonbenign_checks++;
		s_err_receipt.checks++;
		// cur_lba is the device's position from the PREVIOUS transfer: a READ
		// refused before it starts (out of range, no medium) never updates it.
		// For data commands, also decode the LBA and length the guest asked
		// for from the CDB, so the line names the failing request itself.
		uint32_t req_lba = 0, req_len = 0;
		const bool data = is_data_opcode(d->cdb[0]);
		if (data) {
			req_lba = ((uint32_t)d->cdb[2] << 24) | ((uint32_t)d->cdb[3] << 16) |
			          ((uint32_t)d->cdb[4] << 8) | (uint32_t)d->cdb[5];
			req_len = d->cdb[0] == ATAPI_SCSI_READ_12
			    ? ((uint32_t)d->cdb[6] << 24) | ((uint32_t)d->cdb[7] << 16) |
			      ((uint32_t)d->cdb[8] << 8) | (uint32_t)d->cdb[9]
			    : ((uint32_t)d->cdb[7] << 8) | (uint32_t)d->cdb[8];
		}
		if (data)
			err_receipt(&s_err_printed_check, "check",
			            "[ATAPI-ERR] check opcode=0x%02x sense=%u/%02x/%02x cur_lba=%llu "
			            "blocks_read=%llu req_lba=%u req_len=%u (count=%llu)",
			            (unsigned)d->cdb[0], (unsigned)sense_key, (unsigned)asc,
			            (unsigned)ascq, (unsigned long long)d->cur_lba,
			            (unsigned long long)d->blocks_read, (unsigned)req_lba,
			            (unsigned)req_len, (unsigned long long)s_err_receipt.checks);
		else
			err_receipt(&s_err_printed_check, "check",
			            "[ATAPI-ERR] check opcode=0x%02x sense=%u/%02x/%02x cur_lba=%llu "
			            "blocks_read=%llu (count=%llu)",
			            (unsigned)d->cdb[0], (unsigned)sense_key, (unsigned)asc,
			            (unsigned)ascq, (unsigned long long)d->cur_lba,
			            (unsigned long long)d->blocks_read,
			            (unsigned long long)s_err_receipt.checks);
	}
	set_check_condition_quiet(d, sense_key, asc, ascq);
}

// Load up to `len` bytes (already assembled by the caller into d->buf, offset 0) as
// a data-in phase, honoring the saved host byte-count limit by capping this
// FIRST block's size; `bytes_remaining` tracks what's left for continuation blocks
// (see continue_data_in_static below). Static command payloads (INQUIRY, REQUEST
// SENSE, READ CAPACITY, MODE SENSE) are always <= 64 bytes in this device's
// supported command set — chaining across blocks only matters if the host declares
// an unusually small host limit, which real drivers essentially never do; it
// is still handled correctly (not just clamped/truncated) for spec conformance.
static void begin_data_in_static(AtapiDevice *d, uint32_t total_len)
{
	uint32_t block = d->host_byte_count_limit ? d->host_byte_count_limit : total_len;
	if (d->dma_mode)
		block = total_len;   // #2524: DMA ignores the byte count limit (QEMU validate_bcl)
	if (block > total_len)
		block = total_len;
	if (block > ATAPI_MAX_DRQ_BLOCK)
		block = ATAPI_MAX_DRQ_BLOCK;
	d->data_idx = 0;
	d->data_len = block;
	// During a data phase ByteCount is device output: publish the number of
	// bytes available in THIS DRQ block, not the maximum the host requested.
	// QEMU's same-ROM oracle reports exact reply sizes here (8/18/36/etc.).
	d->byte_count_limit = (uint16_t)block;
	d->bytes_remaining = total_len - block;   // remainder still sitting in d->buf beyond `block`
	d->xfer_active = 1;
	d->intr_reason = ATAPI_IR_IO;              // C/D=0 (data), I/O=1 (device->host)
	// A new data phase is GOOD even when it is REQUEST SENSE following a
	// CHECK CONDITION.  Carrying the previous CHK bit forward produces 0x59,
	// which the Mac OS driver treats as another failed command instead of
	// consuming the sense payload.  The oracle's data-phase value is 0x58.
	d->status = ATAPI_SR_DRDY | ATAPI_SR_DSC | ATAPI_SR_DRQ;
	d->error = 0;
	// #2524: a DMA data phase asserts DMARQ, not INTRQ (ATA/ATAPI-6 9.11, QEMU
	// ide_atapi_cmd_reply starts DMA without raising the IRQ); the guest's
	// completion interrupt is the status phase.
	if (!d->dma_mode)
		signal_irq(d);
}

// READ data-in streams whole logical blocks. CD keeps its established 2048-byte
// geometry; the diagnostic direct-access identity uses 512-byte sectors. Keeping
// the size on the device, rather than inferring it from the image, prevents a
// malformed medium from silently changing the hardware class presented to Mac OS.
static bool load_next_read10_block(AtapiDevice *d)
{
	if (d->blocks_left == 0) {
		d->xfer_active = 0;
		return false;
	}
	const uint32_t block_size = d->logical_block_size;
	uint32_t limit = d->host_byte_count_limit ? d->host_byte_count_limit : block_size;
	if (d->dma_mode)
		limit = ATAPI_MAX_DRQ_BLOCK;   // #2524: no byte count limit under DMA
	if (limit > ATAPI_MAX_DRQ_BLOCK)
		limit = ATAPI_MAX_DRQ_BLOCK;
	uint32_t blocks_this_round = limit / block_size;
	if (blocks_this_round == 0)
		blocks_this_round = 1;              // always make forward progress
	if (blocks_this_round > d->blocks_left)
		blocks_this_round = d->blocks_left;

	uint32_t filled = 0;
	for (uint32_t i = 0; i < blocks_this_round; i++) {
		if (!d->backend.read_block ||
		    d->backend.read_block(d->backend.opaque, d->cur_lba, d->buf + filled) != 0) {
			d->backend_errors++;
			s_err_receipt.read_errors++;
			err_receipt(&s_err_printed_read, "read-error",
			            "[ATAPI-ERR] read-error opcode=0x%02x lba=%llu blocks_left=%u "
			            "sense=5/21/00 blocks_read=%llu (count=%llu)",
			            (unsigned)d->cdb[0], (unsigned long long)d->cur_lba,
			            (unsigned)d->blocks_left, (unsigned long long)d->blocks_read,
			            (unsigned long long)s_err_receipt.read_errors);
			latch_warn(d, "atapi: backend read_block failed / past end");
			set_check_condition_quiet(d, ATAPI_SK_ILLEGAL_REQUEST, 0x21, 0x00); // LBA out of range
			return false;
		}
		d->cur_lba++;
		d->blocks_left--;
		d->blocks_read++;
		filled += block_size;
	}
	d->data_idx = 0;
	d->data_len = filled;
	d->byte_count_limit = (uint16_t)filled;
	d->bytes_remaining = (uint64_t)d->blocks_left * block_size;
	d->xfer_active = 1;
	d->intr_reason = ATAPI_IR_IO;
	d->status = ATAPI_SR_DRDY | ATAPI_SR_DSC | ATAPI_SR_DRQ;
	d->error = 0;
	if (!d->dma_mode)   // #2524: per-DRQ-block INTRQ is a PIO handoff only
		signal_irq(d);
	return true;
}

static bool begin_next_write10_phase(AtapiDevice *d)
{
	if (d->blocks_left == 0) return false;
	const uint32_t block_size = d->logical_block_size;
	uint32_t limit = d->host_byte_count_limit ? d->host_byte_count_limit : block_size;
	if (limit > ATAPI_MAX_DRQ_BLOCK) limit = ATAPI_MAX_DRQ_BLOCK;
	uint32_t blocks = limit / block_size;
	if (blocks == 0) blocks = 1;
	if (blocks > d->blocks_left) blocks = d->blocks_left;
	d->data_idx = 0;
	d->data_len = blocks * block_size;
	d->byte_count_limit = (uint16_t)d->data_len;
	d->bytes_remaining = (uint64_t)d->blocks_left * block_size;
	d->data_out_active = 1;
	d->xfer_active = 1;
	d->intr_reason = 0; // C/D=0, I/O=0: the host owns the data phase.
	d->status = ATAPI_SR_DRDY | ATAPI_SR_DSC | ATAPI_SR_DRQ;
	d->error = 0;
	signal_irq(d);
	return true;
}

// ---------------------------------------------------------------------------
// SCSI command implementations

static void cmd_test_unit_ready(AtapiDevice *d)
{
	d->test_unit_ready_cmds++;
	if (!d->present) {
		set_check_condition(d, ATAPI_SK_NOT_READY, 0x3A, 0x00); // MEDIUM NOT PRESENT
		return;
	}
	enter_status_phase(d, false);
}

static void cmd_request_sense(AtapiDevice *d)
{
	d->request_sense_cmds++;
	uint8_t alloc_len = d->cdb[4];
	uint8_t *b = d->buf;
	memset(b, 0, 18);
	b[0] = 0x70;                 // current errors, fixed format
	b[2] = d->sense_key;
	b[7] = 18 - 8;                // additional sense length
	b[12] = d->sense_asc;
	b[13] = d->sense_ascq;
	uint32_t len = alloc_len && alloc_len < 18 ? alloc_len : 18;
	// REQUEST SENSE's own completion must NOT itself report CHECK CONDITION for the
	// sense data it is delivering (that would be an infinite loop) — always GOOD.
	begin_data_in_static(d, len);
}

static void cmd_inquiry(AtapiDevice *d)
{
	d->inquiry_cmds++;
	uint8_t alloc_len = d->cdb[4];
	uint8_t *b = d->buf;
	memset(b, 0, 36);
	b[0] = d->peripheral_type;
	b[1] = 0x80;                  // RMB=1 (removable medium)
	b[2] = 0x02;                  // ANSI version
	b[3] = 0x02;                  // response data format
	b[4] = 36 - 5;                // additional length
	memcpy(b + 8, "NewSheep", 8);
	memcpy(b + 16,
	       d->peripheral_type == ATAPI_PERIPHERAL_DIRECT_ACCESS
	           ? "Virtual Zip     " : "Virtual CD-ROM  ", 16);
	memcpy(b + 32, "1.0 ", 4);
	uint32_t len = (alloc_len && alloc_len < 36) ? alloc_len : 36;
	begin_data_in_static(d, len);
}

static void cmd_read_capacity_10(AtapiDevice *d)
{
	d->read_capacity_cmds++;
	if (!d->present || d->backend.total_blocks == 0) {
		set_check_condition(d, ATAPI_SK_NOT_READY, 0x3A, 0x00);
		return;
	}
	uint64_t last_lba = d->backend.total_blocks - 1;
	uint8_t *b = d->buf;
	b[0] = (uint8_t)(last_lba >> 24); b[1] = (uint8_t)(last_lba >> 16);
	b[2] = (uint8_t)(last_lba >> 8);  b[3] = (uint8_t)(last_lba);
	const uint32_t size = d->logical_block_size;
	b[4] = (uint8_t)(size >> 24); b[5] = (uint8_t)(size >> 16);
	b[6] = (uint8_t)(size >> 8);  b[7] = (uint8_t)size;
	begin_data_in_static(d, 8);
}

static void cmd_mode_sense(AtapiDevice *d, bool is10)
{
	d->mode_sense_cmds++;
	// Mac OS's CD driver uses MMC page 0x2a to decide whether Finder's Eject
	// command may request a tray unload. A header-only success leaves Eject
	// visible but reduces it to START STOP without LOEJ, so the disc never leaves
	// the guest. Advertise only the mechanics this virtual drive actually models.
	const bool write_protected = !d->backend.writable || !d->backend.write_block;
	const uint8_t page_code = d->cdb[2] & 0x3fu;
	uint8_t *b = d->buf;
	const uint32_t header_len = is10 ? 8u : 4u;
	uint32_t len = header_len;
	memset(b, 0, 32);
	if (is10) {
		b[3] = write_protected ? 0x80 : 0;
	} else {
		b[2] = write_protected ? 0x80 : 0;
	}
	if (d->peripheral_type == ATAPI_PERIPHERAL_CDROM &&
	    (page_code == 0x2au || page_code == 0x3fu)) {
		uint8_t *page = b + header_len;
		page[0] = 0x2a;              // MMC CD/DVD capabilities and mechanical status
		page[1] = 0x12;              // 18 payload bytes follow
		// MMC-3 5.3.4: Lock State is bit 1. Bit 2 is the separate Prevent
		// Jumper capability and must not change in response to PREVENT/ALLOW.
		page[6] = 0x29 | (d->prevent_removal ? 0x02 : 0x00);
		len += 20;
	}
	if (is10) {
		const uint16_t mode_len = (uint16_t)(len - 2u);
		b[0] = (uint8_t)(mode_len >> 8); b[1] = (uint8_t)mode_len;
	} else {
		b[0] = (uint8_t)(len - 1u);
	}
	const uint16_t allocation = is10
	    ? (uint16_t)(((uint16_t)d->cdb[7] << 8) | d->cdb[8])
	    : d->cdb[4];
	if (allocation && allocation < len) len = allocation;
	begin_data_in_static(d, len);
}

// Shared by READ(10) and READ(12) — same 32-bit LBA field, only the transfer-length
// field's width/offset differs between the two CDB formats.
static void begin_read(AtapiDevice *d, uint32_t lba, uint32_t count)
{
	if (!d->present) {
		set_check_condition(d, ATAPI_SK_NOT_READY, 0x3A, 0x00);
		return;
	}
	if (count == 0) {
		enter_status_phase(d, false);   // spec: transfer 0 blocks -> immediate GOOD
		return;
	}
	if ((uint64_t)lba + count > d->backend.total_blocks) {
		set_check_condition(d, ATAPI_SK_ILLEGAL_REQUEST, 0x21, 0x00); // LBA out of range
		return;
	}
	d->cur_lba = lba;
	d->blocks_left = count;
	d->pacing_ready_ns = 0;
	load_next_read10_block(d);
	if (__builtin_expect(d->pacing_enabled && d->dma_mode && d->xfer_active &&
	                     d->pacing_clock_fn != NULL, 0)) {
		const uint64_t now_ns = d->pacing_clock_fn(d->pacing_clock_opaque);
		uint64_t delay_ns = (uint64_t)count * d->pacing_ns_per_block;
		if (!d->pacing_has_last_lba || (uint64_t)lba != d->pacing_last_lba)
			delay_ns += d->pacing_seek_ns;
		d->pacing_last_lba = (uint64_t)lba + count;
		d->pacing_has_last_lba = 1;
		d->pacing_ready_ns = delay_ns ? (now_ns + delay_ns) : 0;
	}
}

static void cmd_read_10(AtapiDevice *d)
{
	d->read10_cmds++;
	uint32_t lba = ((uint32_t)d->cdb[2] << 24) | ((uint32_t)d->cdb[3] << 16) |
	               ((uint32_t)d->cdb[4] << 8) | (uint32_t)d->cdb[5];
	uint32_t count = ((uint32_t)d->cdb[7] << 8) | (uint32_t)d->cdb[8];
	begin_read(d, lba, count);
}

static void cmd_write_10(AtapiDevice *d)
{
	d->write10_cmds++;
	const uint32_t lba = ((uint32_t)d->cdb[2] << 24) | ((uint32_t)d->cdb[3] << 16) |
	                     ((uint32_t)d->cdb[4] << 8) | (uint32_t)d->cdb[5];
	const uint32_t count = ((uint32_t)d->cdb[7] << 8) | (uint32_t)d->cdb[8];
	if (!d->present) {
		set_check_condition(d, ATAPI_SK_NOT_READY, 0x3A, 0x00);
		return;
	}
	if (!d->backend.writable || !d->backend.write_block) {
		set_check_condition(d, ATAPI_SK_DATA_PROTECT, 0x27, 0x00); // WRITE PROTECTED
		return;
	}
	if ((uint64_t)lba + count > d->backend.total_blocks) {
		set_check_condition(d, ATAPI_SK_ILLEGAL_REQUEST, 0x21, 0x00);
		return;
	}
	if (count == 0) {
		enter_status_phase(d, false);
		return;
	}
	d->cur_lba = lba;
	d->blocks_left = count;
	begin_next_write10_phase(d);
}

// READ(12) (0xA8): same LBA field as READ(10) (CDB bytes 2-5), but a 32-bit
// transfer-length field at bytes 6-9 instead of READ(10)'s 16-bit bytes 7-8 —
// lets a host request more than 65535 blocks in one command.
static void cmd_read_12(AtapiDevice *d)
{
	d->read12_cmds++;
	uint32_t lba = ((uint32_t)d->cdb[2] << 24) | ((uint32_t)d->cdb[3] << 16) |
	               ((uint32_t)d->cdb[4] << 8) | (uint32_t)d->cdb[5];
	uint32_t count = ((uint32_t)d->cdb[6] << 24) | ((uint32_t)d->cdb[7] << 16) |
	                 ((uint32_t)d->cdb[8] << 8) | (uint32_t)d->cdb[9];
	begin_read(d, lba, count);
}

// LBA -> MSF (minute:second:frame, 75 frames/sec, 2-second/150-frame lead-in offset)
// per the Red Book address convention MMC's MSF fields report in.
static void lba_to_msf(uint32_t lba, uint8_t *m, uint8_t *s, uint8_t *f)
{
	uint32_t frame = lba + 150;
	*m = (uint8_t)(frame / (75 * 60));
	*s = (uint8_t)((frame / 75) % 60);
	*f = (uint8_t)(frame % 75);
}

static void write_toc_addr(uint8_t *b, uint32_t lba, bool msf)
{
	if (msf) {
		uint8_t m, s, f;
		lba_to_msf(lba, &m, &s, &f);
		b[0] = 0; b[1] = m; b[2] = s; b[3] = f;
	} else {
		b[0] = (uint8_t)(lba >> 24); b[1] = (uint8_t)(lba >> 16);
		b[2] = (uint8_t)(lba >> 8);  b[3] = (uint8_t)lba;
	}
}

// READ TOC/PMA/ATIP (0x43), format 0 (normal TOC) only: single data track (track 1,
// ADR=1/CONTROL=4 - data, uninterrupted) covering the whole backend image, plus the
// standard lead-out descriptor (track number 0xAA) at total_blocks. This is enough
// for a driver's disc-structure probe on a single-data-track image; multi-session /
// audio-track TOC formats are not modeled (this backend only ever serves one data
// track).
static void cmd_read_toc(AtapiDevice *d)
{
	d->read_toc_cmds++;
	if (d->peripheral_type != ATAPI_PERIPHERAL_CDROM) {
		set_check_condition(d, ATAPI_SK_ILLEGAL_REQUEST, 0x20, 0x00);
		return;
	}
	if (!d->present) {
		set_check_condition(d, ATAPI_SK_NOT_READY, 0x3A, 0x00);
		return;
	}
	uint8_t format = d->cdb[2] & 0x0Fu;
	if (format != 0) {
		set_check_condition(d, ATAPI_SK_ILLEGAL_REQUEST, 0x24, 0x00); // INVALID FIELD IN CDB
		return;
	}
	bool msf = (d->cdb[1] & 0x02u) != 0;
	uint16_t alloc_len = ((uint16_t)d->cdb[7] << 8) | d->cdb[8];

	uint8_t *b = d->buf;
	memset(b, 0, 20);
	uint16_t toc_len = 2 + 8 + 8;   // first/last track bytes + track-1 descriptor + lead-out descriptor
	b[0] = (uint8_t)(toc_len >> 8); b[1] = (uint8_t)toc_len;
	b[2] = 1;                        // first track number
	b[3] = 1;                        // last track number
	b[4 + 1] = 0x14;                 // ADR=1, CONTROL=4 (data track, uninterrupted)
	b[4 + 2] = 1;                    // track number
	write_toc_addr(b + 4 + 4, 0, msf);
	b[12 + 1] = 0x14;
	b[12 + 2] = 0xAA;                // lead-out track number
	write_toc_addr(b + 12 + 4, (uint32_t)d->backend.total_blocks, msf);

	uint32_t total = 20;
	uint32_t len = (alloc_len && alloc_len < total) ? alloc_len : total;
	begin_data_in_static(d, len);
}

static void cmd_start_stop_unit(AtapiDevice *d)
{
	d->start_stop_cmds++;
	d->last_start_stop_control = d->cdb[4];
	const bool load_eject = (d->cdb[4] & 0x02u) != 0;
	const bool start = (d->cdb[4] & 0x01u) != 0;
	if (load_eject && !start) {
		if (d->prevent_removal) {
			set_check_condition(d, ATAPI_SK_ILLEGAL_REQUEST, 0x53, 0x02);
			return;
		}
		if (d->present) {
			d->present = 0;
			d->unit_attention = 1;
			d->sense_key = ATAPI_SK_UNIT_ATTENTION;
			d->sense_asc = 0x28;
			d->sense_ascq = 0;
			d->media_generation++;
			d->guest_ejects++;
		}
	}
	enter_status_phase(d, false);
}

static void cmd_prevent_allow(AtapiDevice *d)
{
	d->prevent_allow_cmds++;
	d->prevent_removal = (d->cdb[4] & 1u) != 0;
	enter_status_phase(d, false);
}

// Dispatch a fully-collected 12-byte CDB.
static void exec_cdb(AtapiDevice *d)
{
	if (d->unit_attention && d->cdb[0] != ATAPI_SCSI_REQUEST_SENSE &&
	    d->cdb[0] != ATAPI_SCSI_INQUIRY) {
		d->unit_attention = 0;
		set_check_condition(d, ATAPI_SK_UNIT_ATTENTION, 0x28, 0x00);
		return;
	}
	switch (d->cdb[0]) {
	case ATAPI_SCSI_TEST_UNIT_READY:  cmd_test_unit_ready(d); break;
	case ATAPI_SCSI_REQUEST_SENSE:    cmd_request_sense(d); break;
	case ATAPI_SCSI_INQUIRY:          cmd_inquiry(d); break;
	case ATAPI_SCSI_READ_CAPACITY_10: cmd_read_capacity_10(d); break;
	case ATAPI_SCSI_READ_10:          cmd_read_10(d); break;
	case ATAPI_SCSI_WRITE_10:         cmd_write_10(d); break;
	case ATAPI_SCSI_READ_12:          cmd_read_12(d); break;
	case ATAPI_SCSI_MODE_SENSE_6:     cmd_mode_sense(d, false); break;
	case ATAPI_SCSI_MODE_SENSE_10:    cmd_mode_sense(d, true); break;
	case ATAPI_SCSI_START_STOP_UNIT:  cmd_start_stop_unit(d); break;
	case ATAPI_SCSI_PREVENT_ALLOW:    cmd_prevent_allow(d); break;
	case ATAPI_SCSI_READ_TOC:         cmd_read_toc(d); break;
	default:
		d->bad_cdbs++;
		d->last_bad_opcode = d->cdb[0];
		latch_warn(d, "atapi: unsupported SCSI command - CHECK CONDITION");
		set_check_condition(d, ATAPI_SK_ILLEGAL_REQUEST, 0x20, 0x00); // INVALID COMMAND OPCODE
		break;
	}
}

// ---------------------------------------------------------------------------
// PACKET command entry (Command register write = 0xA0)

static void begin_packet(AtapiDevice *d)
{
	d->packet_cmds++;
	// The host writes its maximum before Command=PACKET.  Preserve it before
	// subsequent data phases replace the public registers with actual sizes.
	d->host_byte_count_limit = d->byte_count_limit;
	d->cdb_idx = 0;
	memset(d->cdb, 0, sizeof(d->cdb));
	d->awaiting_cdb = 1;
	d->intr_reason = ATAPI_IR_CD;   // C/D=1 (command), I/O=0 (host->device)
	d->status = ATAPI_SR_DRDY | ATAPI_SR_DSC | ATAPI_SR_DRQ;
	d->error = 0;
	// No INTRQ here: CDB-phase DRQ assertion is synchronous with the Command write in
	// this PIO-only model (no BSY delay to signal), matching non-overlapped PACKET
	// devices that don't interrupt for CDB readiness.
}

static void build_identify_packet(AtapiDevice *d)
{
	uint8_t *b = d->buf;
	memset(b, 0, 512);
	// Word 0 carries the SCSI peripheral type in bits 12:8. Preserve the
	// established 0x85c0 CD value; direct-access therefore becomes 0x80c0.
	const uint16_t word0 = (uint16_t)(0x80C0u | ((uint16_t)d->peripheral_type << 8));
	b[0] = (uint8_t)word0; b[1] = (uint8_t)(word0 >> 8);
	memset(b + 20, ' ', 10);              // serial number
	memset(b + 46, ' ', 8);               // firmware revision
	const char *model = d->peripheral_type == ATAPI_PERIPHERAL_DIRECT_ACCESS
	    ? "NEWSHEEP VIRTUAL ZIP                   "
	    : "NEWSHEEP VIRTUAL CD-ROM                ";
	memcpy(b + 54, model, 40);
	if (d->dma_capable && d->peripheral_type == ATAPI_PERIPHERAL_CDROM) {
		// #2524 (NS_M18_ATAPI_DMA=1): advertise Multiword DMA 0-2 the way QEMU's
		// ide_atapi_identify does under USE_DMA_CDROM (hw/ide/core.c): word 49
		// bit 8 DMA + bit 9 LBA, words 64-70 valid (word 53 bit 1), word 63
		// modes 0-2 plus the selected-mode bit SET FEATURES wrote, and the
		// QEMU cycle-time words 64-68. Ultra DMA (word 88, word 53 bit 2) is
		// deliberately NOT advertised: no measured guest needs it, and keeping
		// one DMA family bounds the SET FEATURES modes we must accept.
		uint16_t w63 = 0x0007;
		if (d->mwdma_selected)
			w63 |= (uint16_t)(1u << (d->mwdma_selected - 1 + 8));
		const struct { unsigned word; uint16_t v; } dma_words[] = {
			{ 49, (1u << 9) | (1u << 8) }, { 53, 0x0002 }, { 63, w63 },
			{ 64, 0x0003 }, { 65, 0x00b4 }, { 66, 0x00b4 }, { 67, 0x012c }, { 68, 0x00b4 },
		};
		for (const auto &w : dma_words) {
			b[2 * w.word] = (uint8_t)w.v;
			b[2 * w.word + 1] = (uint8_t)(w.v >> 8);
		}
	}
	d->data_idx = 0;
	d->data_len = 512;
	d->xfer_active = 0;   // single block, no continuation needed (fixed 256-word block)
}

static void exec_command(AtapiDevice *d, uint8_t cmd)
{
	d->error = 0;
	switch (cmd) {
	case ATAPI_CMD_PACKET:
		begin_packet(d);
		break;
	case ATAPI_CMD_IDENTIFY_PACKET:
		d->identify_cmds++;
		build_identify_packet(d);
		d->status = (uint8_t)((d->status & ~ATAPI_SR_BSY) | ATAPI_SR_DRQ | ATAPI_SR_DRDY);
		d->intr_reason = ATAPI_IR_IO;
		signal_irq(d);
		break;
	default:
		latch_warn(d, "atapi: unsupported ATA command on the PACKET taskfile");
		enter_status_phase(d, false);
		d->status |= ATAPI_SR_CHK;
		d->error = 0x04;   // ABRT-equivalent (bit 2), no ATAPI-specific code needed here
		break;
	}
}

// ---------------------------------------------------------------------------
// Data-port FIFO reads (data-in phase for any of the above)

// A data-in DRQ block has been fully consumed: load the next block, slide a
// static payload's window, or enter the status phase.
static void advance_data_in(AtapiDevice *d)
{
	if (d->bytes_remaining > 0 && d->xfer_active) {
		if (d->blocks_left > 0) {
			load_next_read10_block(d);           // READ(10) continuation
		} else {
			// Static-payload continuation: the remaining bytes already sit in
			// d->buf past the previous block's window; slide the window down.
			uint32_t served = d->data_len;
			if (served > ATAPI_MAX_DRQ_BLOCK ||
			    d->bytes_remaining > ATAPI_MAX_DRQ_BLOCK - served) {
				latch_warn(d, "atapi: invalid static data-in remainder");
				enter_status_phase(d, false);
				return;
			}
			memmove(d->buf, d->buf + served, d->bytes_remaining);
			begin_data_in_static(d, d->bytes_remaining);
		}
	} else {
		enter_status_phase(d, false);
	}
}

static uint32_t data_read(AtapiDevice *d, unsigned size)
{
	uint32_t v = 0;
	for (unsigned i = 0; i < size; i++) {
		uint8_t byte = 0;
		if (d->data_idx < d->data_len)
			byte = d->buf[d->data_idx++];
		v |= (uint32_t)byte << (8 * i);
	}
	if (d->data_len && d->data_idx >= d->data_len)
		advance_data_in(d);
	return v;
}

// #2524: the DBDMA INPUT side of a DMA-mode data-in phase. Same block
// continuation as the Data port (advance_data_in), but a bulk copy: the bytes
// never become guest MMIO reads, which is the work DMA removes.
uint32_t AtapiDmaRead(AtapiDevice *d, uint8_t *dst, uint32_t len)
{
	if (!d)
		return 0;
	if (!AtapiDmaTransferReady(d)) {
		d->pacing_stalls++;
		return 0;
	}
	d->pacing_ready_ns = 0;
	uint32_t moved = 0;
	while (moved < len && d->dma_mode && d->xfer_active && !d->data_out_active &&
	       (d->status & ATAPI_SR_DRQ) && d->data_idx < d->data_len) {
		uint32_t n = d->data_len - d->data_idx;
		if (n > len - moved)
			n = len - moved;
		memcpy(dst + moved, d->buf + d->data_idx, n);
		d->data_idx += n;
		moved += n;
		if (d->data_idx >= d->data_len)
			advance_data_in(d);
	}
	d->dma_bytes += moved;
	return moved;
}

// This model represents ONE ATAPI unit, which only ever answers as device 0
// (master). Selecting device 1 (slave — absent on this bus) must read back
// distinctly from device 0, exactly like dev_ata.cpp's own
// absent_slave_selected() contract (QEMU-differential-derived: Status/AltStatus
// read 0x00 for an absent slave). Confirmed by RE (#367 recon, 2026-07-28): the
// read side of this contract was missing here, so a slave-select readback was
// indistinguishable from device 0's — the guest's boot-time bus scan treated
// that as an ambiguous/failed enumeration and abandoned the controller before
// ever issuing IDENTIFY PACKET DEVICE or PACKET.
static bool atapi_absent_slave_selected(const AtapiDevice *d)
{
	return (d->device & ATAPI_DEV_DRV) != 0;
}

// ---------------------------------------------------------------------------
// MMIODevice trampolines

uint64_t AtapiRead(void *opaque, uint32_t addr, unsigned size)
{
	AtapiDevice *d = (AtapiDevice *)opaque;
	uint32_t off = addr - d->base;
	d->reads++;

	if (off == ATAPI_REG_DATA)
		return data_read(d, (size >= 2) ? size : 2);

	if (size != 1)
		latch_warn(d, "atapi: non-8-bit access to a taskfile register");

	switch (off) {
	case ATAPI_REG_ERROR:        return d->error;
	case ATAPI_REG_INTRREASON:   return d->intr_reason;
	case ATAPI_REG_UNUSED_SIG:   return 0x01;   // fixed signature byte
	case ATAPI_REG_BYTECNT_LOW:  return (uint8_t)(d->byte_count_limit & 0xFF);
	case ATAPI_REG_BYTECNT_HIGH: return (uint8_t)((d->byte_count_limit >> 8) & 0xFF);
	case ATAPI_REG_DEVICE:       return d->device;
	case ATAPI_REG_STATUS: {
		if (atapi_absent_slave_selected(d)) return 0;
		const uint8_t status = d->status;
		clear_irq(d);   // Status read acknowledges INTRQ (identical contract to ATA)
		return status;
	}
	case ATAPI_REG_ALTSTATUS:
		return atapi_absent_slave_selected(d) ? 0 : d->status;
	default:
		latch_warn(d, "atapi: read of unknown taskfile offset");
		return 0xFFu;
	}
}

void AtapiWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	AtapiDevice *d = (AtapiDevice *)opaque;
	uint32_t off = addr - d->base;
	uint32_t v = (uint32_t)value;
	d->writes++;

	if (off == ATAPI_REG_DATA) {
		if (d->awaiting_cdb) {
			// CDB arrives as 6 words (12 bytes); accept 1/2/4-byte writes uniformly.
			for (unsigned i = 0; i < ((size >= 2) ? size : 2) && d->cdb_idx < ATAPI_CDB_LEN; i++) {
				d->cdb[d->cdb_idx++] = (uint8_t)((v >> (8 * i)) & 0xFF);
			}
			if (d->cdb_idx >= ATAPI_CDB_LEN) {
				d->awaiting_cdb = 0;
				d->status |= ATAPI_SR_BSY;
				exec_cdb(d);
				d->status &= (uint8_t)~ATAPI_SR_BSY;
			}
		} else if (d->data_out_active) {
			const uint32_t block_size = d->logical_block_size;
			if ((block_size != ATAPI_BLOCK_SIZE && block_size != ATAPI_ZIP_BLOCK_SIZE) ||
			    !d->backend.writable || !d->backend.write_block ||
			    d->data_len == 0u || d->data_len > ATAPI_MAX_DRQ_BLOCK ||
			    (d->data_len % block_size) != 0u ||
			    (d->data_len / block_size) > d->blocks_left) {
				d->data_out_active = 0;
				latch_warn(d, "atapi: invalid data-out transfer state");
				set_check_condition_quiet(d, ATAPI_SK_ILLEGAL_REQUEST, 0x0C, 0x02);
				return;
			}
			const unsigned width = (size >= 2) ? size : 2;
			for (unsigned i = 0; i < width && d->data_idx < d->data_len; i++)
				d->buf[d->data_idx++] = (uint8_t)((v >> (8 * i)) & 0xff);
			if (d->data_idx >= d->data_len) {
				const uint32_t blocks = d->data_len / block_size;
				for (uint32_t i = 0; i < blocks; i++) {
					if (d->backend.write_block(d->backend.opaque, d->cur_lba,
					                           d->buf + i * block_size) != 0) {
						d->backend_errors++;
						s_err_receipt.write_errors++;
						err_receipt(&s_err_printed_write, "write-error",
						            "[ATAPI-ERR] write-error lba=%llu sense=5/0c/02 "
						            "blocks_written=%llu (count=%llu)",
						            (unsigned long long)d->cur_lba,
						            (unsigned long long)d->blocks_written,
						            (unsigned long long)s_err_receipt.write_errors);
						latch_warn(d, "atapi: backend write_block failed");
						set_check_condition_quiet(d, ATAPI_SK_ILLEGAL_REQUEST, 0x0C, 0x02);
						return;
					}
					d->cur_lba++;
					d->blocks_left--;
					d->blocks_written++;
				}
				d->data_out_active = 0;
				if (!begin_next_write10_phase(d)) enter_status_phase(d, false);
			}
		} else {
			latch_warn(d, "atapi: Data-port write outside CDB/data-out phase");
		}
		return;
	}

	uint8_t b = (uint8_t)(v & 0xFF);
	switch (off) {
	case ATAPI_REG_FEATURES:
		d->features = b;
		break;
	case ATAPI_REG_INTRREASON:
		break;   // "SectorCount" write in PACKET mode — unused, ignored
	case ATAPI_REG_UNUSED_SIG:
		break;   // read-only signature byte, writes ignored
	case ATAPI_REG_BYTECNT_LOW:
		d->byte_count_limit = (uint16_t)((d->byte_count_limit & 0xFF00) | b);
		break;
	case ATAPI_REG_BYTECNT_HIGH:
		d->byte_count_limit = (uint16_t)((d->byte_count_limit & 0x00FF) | ((uint16_t)b << 8));
		break;
	case ATAPI_REG_DEVICE:
		d->device = b;
		break;
	case ATAPI_REG_COMMAND:
		if (atapi_absent_slave_selected(d)) {
			// This device model represents ONE ATAPI unit; a slave-select write is
			// accepted (no crash) but no command executes against it — matching
			// dev_ata.cpp's own absent-slave-selected contract.
			break;
		}
		exec_command(d, b);
		break;
	case ATAPI_REG_DEVCTRL:
		if ((b & ATAPI_DC_SRST) && !(d->devctrl & ATAPI_DC_SRST)) {
			// Software reset: re-arm the ATAPI signature (keep backend + telemetry).
			d->awaiting_cdb = 0;
			d->xfer_active = 0;
			d->data_out_active = 0;
			d->data_idx = d->data_len = 0;
			d->bytes_remaining = 0;
			d->pacing_ready_ns = 0;
			d->pacing_has_last_lba = 0;
			d->error = 0;
			d->status = ATAPI_SR_DRDY | ATAPI_SR_DSC;
			d->intr_reason = 1;
			d->byte_count_limit = 0x14u | ((uint16_t)0xEBu << 8);  // #367: F2
			clear_irq(d);
		}
		d->devctrl = b;
		update_irq(d);
		break;
	default:
		latch_warn(d, "atapi: write of unknown taskfile offset");
		break;
	}
}

void AtapiReset(AtapiDevice *d, const AtapiBackend *backend)
{
	AtapiReset(d, 0, backend);
}

int AtapiExecutePacket(AtapiDevice *d, const uint8_t cdb[ATAPI_CDB_LEN])
{
	AtapiWrite(d, d->base + ATAPI_REG_COMMAND, 1, ATAPI_CMD_PACKET);
	for (unsigned i = 0; i < ATAPI_CDB_LEN; i += 2)
		AtapiWrite(d, d->base + ATAPI_REG_DATA, 2,
		           (uint16_t)cdb[i] | ((uint16_t)cdb[i + 1] << 8));
	return (d->status & ATAPI_SR_CHK) ? -1 : 0;
}

uint16_t AtapiReadWord(AtapiDevice *d)
{
	return (uint16_t)AtapiRead(d, d->base + ATAPI_REG_DATA, 2);
}

int AtapiDataReady(const AtapiDevice *d)
{
	return (d->status & ATAPI_SR_DRQ) != 0;
}

void AtapiBuildIdentifyPacket(uint8_t out[512])
{
	AtapiDevice probe;
	AtapiReset(&probe, 0, NULL);
	build_identify_packet(&probe);
	memcpy(out, probe.buf, 512);
}

void AtapiBuildIdentifyPacketForDevice(const AtapiDevice *d, uint8_t out[512])
{
	AtapiDevice probe = *d;
	build_identify_packet(&probe);
	memcpy(out, probe.buf, 512);
}

// ---------------------------------------------------------------------------
// Formatter (safe threads only — never bus paths)

size_t AtapiFormatStats(const AtapiDevice *d, char *buf, size_t buflen)
{
	int n = snprintf(buf, buflen,
	    "reads=%llu writes=%llu packet=%llu identify=%llu bad_cdb=%llu last_bad_opcode=0x%02x berr=%llu "
	    "tur=%llu inquiry=%llu req_sense=%llu read_cap=%llu read10=%llu read12=%llu mode_sense=%llu "
	    "start_stop=%llu/last%02x guest_eject=%llu prevent_allow=%llu/locked%u "
	    "read_toc=%llu blocks_read=%llu write10=%llu blocks_written=%llu present=%u "
	    "status=0x%02x sense=%u/%02x/%02x irq=%u pending=%u raises=%llu lowers=%llu "
	    "nonbenign_chk=%llu proc_short_rd=%llu proc_short_zero_B=%llu proc_host_rd_fail=%llu",
	    (unsigned long long)d->reads, (unsigned long long)d->writes,
	    (unsigned long long)d->packet_cmds, (unsigned long long)d->identify_cmds,
	    (unsigned long long)d->bad_cdbs, (unsigned)d->last_bad_opcode,
	    (unsigned long long)d->backend_errors,
	    (unsigned long long)d->test_unit_ready_cmds, (unsigned long long)d->inquiry_cmds,
	    (unsigned long long)d->request_sense_cmds, (unsigned long long)d->read_capacity_cmds,
	    (unsigned long long)d->read10_cmds, (unsigned long long)d->read12_cmds,
	    (unsigned long long)d->mode_sense_cmds,
	    (unsigned long long)d->start_stop_cmds, (unsigned)d->last_start_stop_control,
	    (unsigned long long)d->guest_ejects,
	    (unsigned long long)d->prevent_allow_cmds, (unsigned)d->prevent_removal,
	    (unsigned long long)d->read_toc_cmds, (unsigned long long)d->blocks_read,
	    (unsigned long long)d->write10_cmds, (unsigned long long)d->blocks_written,
	    (unsigned)d->present,
	    (unsigned)d->status, (unsigned)d->sense_key, (unsigned)d->sense_asc, (unsigned)d->sense_ascq,
	    (unsigned)d->irq_asserted, (unsigned)d->irq_pending,
	    (unsigned long long)d->irq_raises, (unsigned long long)d->irq_lowers,
	    // #2524: nonbenign_chk is this device's; proc_* are process-wide across
	    // every ATAPI file backend (a media swap must not erase them), so the
	    // [ATAPI] and [ATAPI-SHARED] lines repeat the same proc_* values.
	    (unsigned long long)d->nonbenign_checks,
	    (unsigned long long)s_err_receipt.short_reads,
	    (unsigned long long)s_err_receipt.short_zero_bytes,
	    (unsigned long long)s_err_receipt.host_read_fails);
	// #2524: DMA fields only when the device advertises DMA, so the default-off
	// summary line stays byte-identical to its pre-DMA form.
	if (n >= 0 && (size_t)n < buflen && d->dma_capable) {
		const int m = snprintf(buf + n, buflen - (size_t)n,
		    " dma=on mwdma=%d dma_cmds=%llu dma_bytes=%llu",
		    d->mwdma_selected ? (int)d->mwdma_selected - 1 : -1,
		    (unsigned long long)d->dma_cmds, (unsigned long long)d->dma_bytes);
		if (m > 0)
			n += m;
	}
	if (n >= 0 && (size_t)n < buflen && d->pacing_enabled) {
		const int m = snprintf(buf + n, buflen - (size_t)n,
		    " pacing=on pacing_stalls=%llu",
		    (unsigned long long)d->pacing_stalls);
		if (m > 0)
			n += m;
	}
	return (n < 0) ? 0 : (size_t)n;
}

// ---------------------------------------------------------------------------
// File-backed backend (prod). pread on a cached fd — no stdio, no malloc.
// Not exercised by the unit test (which uses an in-memory backend).

struct AtapiFileBackend {
	int fd;
	uint32_t block_size;
	int writable;
	uint64_t file_size;
	// CD installation mixes packet/MMIO work with host reads. Time the latter
	// here so a slow installer cannot be mislabeled as an optical-I/O wall.
	// Counts/bytes describe guest-visible fixed 2048-byte transfers: an EOF short
	// read is zero-filled and deliberately remains a full block, making the
	// reported transport opportunity a conservative upper bound.
	// ATAPI bus callbacks and backend close are serialized by the emulator; these
	// diagnostic counters therefore intentionally do not pay for atomics.
	uint64_t read_calls, read_ns, sequential_reads, last_read_lba;
	int have_read_lba;
	int clock_valid;
};

static bool storage_io_profile_enabled()
{
#if NS_ENABLE_DIAGNOSTICS
	static int enabled = -1;
	if (enabled < 0) {
		const char *e = getenv("NS_STORAGE_IO_PROFILE");
		enabled = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	}
	return enabled != 0;
#else
	return false;
#endif
}

static bool storage_profile_now_ns(uint64_t *out)
{
	struct timespec ts;
	if (!out || clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return false;
	*out = (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
	return true;
}

static int file_read_block(void *opaque, uint64_t lba, uint8_t *buf2048)
{
	AtapiFileBackend *f = (AtapiFileBackend *)opaque;
	off_t pos = (off_t)lba * (off_t)f->block_size;
	const bool profile = storage_io_profile_enabled();
	uint64_t t0 = 0, t1 = 0;
	const bool clock_ok = !profile || storage_profile_now_ns(&t0);
	ssize_t r = pread(f->fd, buf2048, f->block_size, pos);
	if (profile) {
		f->read_calls++;
		if (!clock_ok || !storage_profile_now_ns(&t1)) f->clock_valid = 0;
		else f->read_ns += t1 - t0;
		if (f->have_read_lba && lba == f->last_read_lba + 1) f->sequential_reads++;
		f->last_read_lba = lba;
		f->have_read_lba = 1;
	}
	if (r < 0) {
		const int err = errno;
		s_err_receipt.host_read_fails++;
		err_receipt(&s_err_printed_host_fail, "host-read-fail",
		            "[ATAPI-ERR] host-read-fail lba=%llu want=%u errno=%d (count=%llu)",
		            (unsigned long long)lba, (unsigned)f->block_size, err,
		            (unsigned long long)s_err_receipt.host_read_fails);
		return -1;
	}
	if (r < (ssize_t)f->block_size) {
		const uint64_t expected_bytes =
			(!f->writable && f->block_size == ATAPI_BLOCK_SIZE &&
			 (uint64_t)pos < f->file_size &&
			 (f->file_size - (uint64_t)pos) < f->block_size)
				? (f->file_size - (uint64_t)pos)
				: (uint64_t)f->block_size;
		const uint64_t zeroed = f->block_size - (uint64_t)r;
		if ((uint64_t)r < expected_bytes) {
			// #2524: observation only. The guest still gets a zero-filled block and
			// GOOD status, exactly as before. Reporting a CHECK CONDITION instead
			// would change what every guest sees and would need an oracle for the
			// right sense; that is a separate decision. The image size was checked
			// at open, so a short read here means the file shrank under us or the
			// host returned less than asked, and the guest silently got zeros.
			// Count only the unexpectedly missing bytes, excluding legitimate
			// tail-padding past EOF on 512-byte-aligned read-only CD images.
			const uint64_t missing = expected_bytes - (uint64_t)r;
			s_err_receipt.short_reads++;
			s_err_receipt.short_zero_bytes += missing;
			err_receipt(&s_err_printed_short, "short-read",
			            "[ATAPI-ERR] short-read lba=%llu want=%llu got=%lld zero_filled=%llu "
			            "(count=%llu)",
			            (unsigned long long)lba, (unsigned long long)expected_bytes,
			            (long long)r, (unsigned long long)missing,
			            (unsigned long long)s_err_receipt.short_reads);
		}
		memset(buf2048 + r, 0, (size_t)zeroed);
	}
	return 0;
}

static int file_write_block(void *opaque, uint64_t lba, const uint8_t *buf)
{
	AtapiFileBackend *f = (AtapiFileBackend *)opaque;
	if (!f->writable) return -1;
	const off_t pos = (off_t)lba * (off_t)f->block_size;
	return pwrite(f->fd, buf, f->block_size, pos) == (ssize_t)f->block_size ? 0 : -1;
}

static int open_file_backend(const char *path, uint32_t block_size, bool writable,
	                         AtapiBackend *out)
{
	if (!path || !out || (block_size != ATAPI_BLOCK_SIZE && block_size != ATAPI_ZIP_BLOCK_SIZE))
		return -1;
	int fd = open(path, writable ? O_RDWR : O_RDONLY);
	if (fd < 0) return -1;
	off_t size = lseek(fd, 0, SEEK_END);
	/* Read-only CD-ROM images authored on 512-byte APM/HFS boundaries (e.g.
	 * Toast masters whose HFS partition ends on an odd 512-byte multiple)
	 * fit cleanly when the final partial 2 KiB logical sector is zero-padded
	 * past EOF. Writable direct-access media keeps exact block alignment. */
	const bool allow_cd_tail_pad = !writable && block_size == ATAPI_BLOCK_SIZE;
	const uint32_t align = allow_cd_tail_pad ? 512u : block_size;
	if (size <= 0 || ((uint64_t)size % align) != 0) { close(fd); return -1; }

	AtapiFileBackend *f = (AtapiFileBackend *)malloc(sizeof(*f));
	if (!f) { close(fd); return -1; }
	memset(f, 0, sizeof(*f));
	f->fd = fd;
	f->block_size = block_size;
	f->writable = writable ? 1 : 0;
	f->file_size = (uint64_t)size;
	f->clock_valid = 1;

	memset(out, 0, sizeof(*out));
	out->opaque = f;
	out->read_block = file_read_block;
	out->write_block = writable ? file_write_block : NULL;
	out->total_blocks = allow_cd_tail_pad
		? (((uint64_t)size + block_size - 1u) / block_size)
		: ((uint64_t)size / block_size);
	out->block_size = block_size;
	out->writable = writable ? 1 : 0;
	return 0;
}

int AtapiBackendOpenFile(const char *path, AtapiBackend *out)
{
	return open_file_backend(path, ATAPI_BLOCK_SIZE, false, out);
}

int AtapiBackendOpenZipFile(const char *path, bool writable, AtapiBackend *out)
{
	return open_file_backend(path, ATAPI_ZIP_BLOCK_SIZE, writable, out);
}

void AtapiBackendCloseFile(AtapiBackend *b)
{
	if (!b || !b->opaque) return;
	AtapiFileBackend *f = (AtapiFileBackend *)b->opaque;
	if (storage_io_profile_enabled())
		fprintf(stderr,
		        "[ATAPI-BACKEND-PROFILE] reads=%llu bytes=%llu host_ns=%llu sequential=%llu\n",
		        (unsigned long long)f->read_calls,
		        (unsigned long long)(f->read_calls * f->block_size),
		        (unsigned long long)f->read_ns,
		        (unsigned long long)f->sequential_reads);
	if (f->fd >= 0) close(f->fd);
	free(f);
	b->opaque = NULL;
}

/*
 * Clean-room storage flush durability (StopStorage -> FlushWritableStorage,
 * F_FULLFSYNC on macOS, ATA 0xE7/0xEA FLUSH CACHE) and preflight media bounds check.
 *
 * Behavioral/contract inspiration (Tier 2, zero code copied): Ptolemy v1.0-gold
 * (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 * src/block.c, src/ata.c, product/InstallCore.swift, GPL-2.0-or-later):
 *   - F_FULLFSYNC on explicit flush and teardown; ATA 0xE7/0xEA failing with
 *     device error rather than silent success when durability fails;
 *   - APM / HFS+ / bare-HFS volume bitmap extent check against logical st_size.
 * Implemented independently against SheepStation's NewWorldMachine, AtaDevice,
 * AtapiDevice, UsbMassStorage, and sheeplib/preflight.py contracts.
 */
static bool flush_fd_durable(int fd)
{
#ifdef F_FULLFSYNC
	if (fcntl(fd, F_FULLFSYNC) == 0)
		return true;
	if (errno == ENOTSUP || errno == ENOTTY)
		return fsync(fd) == 0;
	return false;
#else
	return fsync(fd) == 0;
#endif
}

bool AtapiBackendFlushFile(const AtapiBackend *b)
{
	if (!b || !b->opaque || b->read_block != file_read_block)
		return true;
	const AtapiFileBackend *f = (const AtapiFileBackend *)b->opaque;
	if (!f->writable || f->fd < 0)
		return true;
	return flush_fd_durable(f->fd);
}

bool AtapiBackendCaptureProfile(const AtapiBackend *b, AtapiBackendProfileSnapshot *out)
{
	if (!out) return false;
	memset(out, 0, sizeof(*out));
	if (!b || !b->opaque || b->read_block != file_read_block ||
	    !storage_io_profile_enabled()) return false;
	const AtapiFileBackend *f = (const AtapiFileBackend *)b->opaque;
	out->clock_valid = f->clock_valid != 0;
	out->read_calls = f->read_calls;
	out->read_bytes = f->read_calls * f->block_size;
	out->read_ns = f->read_ns;
	out->sequential_reads = f->sequential_reads;
	return true;
}

bool AtapiHasInFlightDMA(const AtapiDevice *d)
{
	if (!d)
		return false;
	return d->dma_mode != 0 &&
	       (d->xfer_active != 0 || d->data_out_active != 0 ||
	        d->bytes_remaining != 0 || d->data_idx < d->data_len);
}

static const uint32_t kAtapiStateTag = 0x49505441u; /* "ATPI" */
static const uint16_t kAtapiStateVersion = 1u;

bool AtapiDevice::SaveState(DeviceStateWriter &w) const
{
	if (this->data_len > ATAPI_MAX_DRQ_BLOCK || this->data_idx > this->data_len ||
	    this->cdb_idx > ATAPI_CDB_LEN)
		return false;

	if (!w.BeginBlock(kAtapiStateTag, kAtapiStateVersion))
		return false;
	if (!w.WriteU32(this->base) ||
	    !w.WriteU8(this->present) ||
	    !w.WriteU8(this->error) ||
	    !w.WriteU8(this->features) ||
	    !w.WriteU8(this->intr_reason) ||
	    !w.WriteU16(this->byte_count_limit) ||
	    !w.WriteU8(this->device) ||
	    !w.WriteU8(this->status) ||
	    !w.WriteU8(this->devctrl) ||
	    !w.WriteBytes(this->cdb, sizeof(this->cdb)) ||
	    !w.WriteU32(this->cdb_idx) ||
	    !w.WriteU8(this->awaiting_cdb) ||
	    !w.WriteU32(this->data_idx) ||
	    !w.WriteU32(this->data_len) ||
	    !w.WriteBytes(this->buf, this->data_len) ||
	    !w.WriteU32(this->bytes_remaining) ||
	    !w.WriteU8(this->xfer_active) ||
	    !w.WriteU8(this->sense_key) ||
	    !w.WriteU8(this->sense_asc) ||
	    !w.WriteU8(this->sense_ascq) ||
	    !w.WriteU8(this->unit_attention) ||
	    !w.WriteU8(this->prevent_removal) ||
	    !w.WriteU64(this->media_generation) ||
	    !w.WriteU64(this->guest_ejects) ||
	    !w.WriteU64(this->cur_lba) ||
	    !w.WriteU32(this->blocks_left) ||
	    !w.WriteU8(this->irq_pending) ||
	    !w.WriteU8(this->irq_asserted) ||
	    !w.WriteU16(this->host_byte_count_limit) ||
	    !w.WriteU8(this->peripheral_type) ||
	    !w.WriteU32(this->logical_block_size) ||
	    !w.WriteU8(this->data_out_active) ||
	    !w.WriteU8(this->dma_capable) ||
	    !w.WriteU8(this->dma_mode) ||
	    !w.WriteU8(this->mwdma_selected) ||
	    !w.WriteU8(this->warned) ||
	    !w.WriteU8(this->last_bad_opcode) ||
	    !w.WriteU8(this->last_start_stop_control) ||
	    !w.WriteU64(this->reads) ||
	    !w.WriteU64(this->writes) ||
	    !w.WriteU64(this->packet_cmds) ||
	    !w.WriteU64(this->identify_cmds) ||
	    !w.WriteU64(this->bad_cdbs) ||
	    !w.WriteU64(this->backend_errors) ||
	    !w.WriteU64(this->test_unit_ready_cmds) ||
	    !w.WriteU64(this->inquiry_cmds) ||
	    !w.WriteU64(this->read_capacity_cmds) ||
	    !w.WriteU64(this->read10_cmds) ||
	    !w.WriteU64(this->read12_cmds) ||
	    !w.WriteU64(this->request_sense_cmds) ||
	    !w.WriteU64(this->mode_sense_cmds) ||
	    !w.WriteU64(this->start_stop_cmds) ||
	    !w.WriteU64(this->prevent_allow_cmds) ||
	    !w.WriteU64(this->read_toc_cmds) ||
	    !w.WriteU64(this->blocks_read) ||
	    !w.WriteU64(this->irq_raises) ||
	    !w.WriteU64(this->irq_lowers) ||
	    !w.WriteU64(this->blocks_written) ||
	    !w.WriteU64(this->write10_cmds) ||
	    !w.WriteU64(this->nonbenign_checks) ||
	    !w.WriteU64(this->dma_cmds) ||
	    !w.WriteU64(this->dma_bytes))
		return false;
	return w.EndBlock();
}

bool AtapiDevice::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kAtapiStateTag, kAtapiStateVersion, &sub))
		return false;

	uint32_t base_v = 0, cdb_idx_v = 0, data_idx_v = 0, data_len_v = 0;
	uint32_t bytes_remaining_v = 0, blocks_left_v = 0, logical_block_size_v = 0;
	uint16_t byte_count_limit_v = 0, host_byte_count_limit_v = 0;
	uint8_t present_v = 0, error_v = 0, features_v = 0, intr_reason_v = 0;
	uint8_t device_v = 0, status_v = 0, devctrl_v = 0, awaiting_cdb_v = 0;
	uint8_t cdb_v[ATAPI_CDB_LEN];
	uint8_t xfer_active_v = 0, sense_key_v = 0, sense_asc_v = 0, sense_ascq_v = 0;
	uint8_t unit_attention_v = 0, prevent_removal_v = 0;
	uint8_t irq_pending_v = 0, irq_asserted_v = 0;
	uint8_t peripheral_type_v = 0, data_out_active_v = 0;
	uint8_t dma_capable_v = 0, dma_mode_v = 0, mwdma_selected_v = 0;
	uint8_t warned_v = 0, last_bad_opcode_v = 0, last_start_stop_control_v = 0;
	uint64_t media_generation_v = 0, guest_ejects_v = 0, cur_lba_v = 0;
	uint64_t reads_v = 0, writes_v = 0, packet_cmds_v = 0, identify_cmds_v = 0;
	uint64_t bad_cdbs_v = 0, backend_errors_v = 0;
	uint64_t tur_v = 0, inq_v = 0, rcap_v = 0, r10_v = 0, r12_v = 0;
	uint64_t rsense_v = 0, msense_v = 0, ssu_v = 0, prev_v = 0, rtoc_v = 0;
	uint64_t blocks_read_v = 0, irq_raises_v = 0, irq_lowers_v = 0;
	uint64_t blocks_written_v = 0, write10_cmds_v = 0, nonbenign_checks_v = 0;
	uint64_t dma_cmds_v = 0, dma_bytes_v = 0;

	if (!sub.ReadU32(&base_v) ||
	    !sub.ReadU8(&present_v) ||
	    !sub.ReadU8(&error_v) ||
	    !sub.ReadU8(&features_v) ||
	    !sub.ReadU8(&intr_reason_v) ||
	    !sub.ReadU16(&byte_count_limit_v) ||
	    !sub.ReadU8(&device_v) ||
	    !sub.ReadU8(&status_v) ||
	    !sub.ReadU8(&devctrl_v) ||
	    !sub.ReadBytes(cdb_v, sizeof(cdb_v)) ||
	    !sub.ReadU32(&cdb_idx_v) ||
	    !sub.ReadU8(&awaiting_cdb_v) ||
	    !sub.ReadU32(&data_idx_v) ||
	    !sub.ReadU32(&data_len_v))
		return false;

	if (cdb_idx_v > ATAPI_CDB_LEN ||
	    data_len_v > ATAPI_MAX_DRQ_BLOCK ||
	    data_idx_v > data_len_v)
		return false;

	std::vector<uint8_t> fifo_buf(data_len_v);
	if (data_len_v > 0 && !sub.ReadBytes(&fifo_buf[0], data_len_v))
		return false;

	if (!sub.ReadU32(&bytes_remaining_v) ||
	    !sub.ReadU8(&xfer_active_v) ||
	    !sub.ReadU8(&sense_key_v) ||
	    !sub.ReadU8(&sense_asc_v) ||
	    !sub.ReadU8(&sense_ascq_v) ||
	    !sub.ReadU8(&unit_attention_v) ||
	    !sub.ReadU8(&prevent_removal_v) ||
	    !sub.ReadU64(&media_generation_v) ||
	    !sub.ReadU64(&guest_ejects_v) ||
	    !sub.ReadU64(&cur_lba_v) ||
	    !sub.ReadU32(&blocks_left_v) ||
	    !sub.ReadU8(&irq_pending_v) ||
	    !sub.ReadU8(&irq_asserted_v) ||
	    !sub.ReadU16(&host_byte_count_limit_v) ||
	    !sub.ReadU8(&peripheral_type_v) ||
	    !sub.ReadU32(&logical_block_size_v) ||
	    !sub.ReadU8(&data_out_active_v) ||
	    !sub.ReadU8(&dma_capable_v) ||
	    !sub.ReadU8(&dma_mode_v) ||
	    !sub.ReadU8(&mwdma_selected_v) ||
	    !sub.ReadU8(&warned_v) ||
	    !sub.ReadU8(&last_bad_opcode_v) ||
	    !sub.ReadU8(&last_start_stop_control_v) ||
	    !sub.ReadU64(&reads_v) ||
	    !sub.ReadU64(&writes_v) ||
	    !sub.ReadU64(&packet_cmds_v) ||
	    !sub.ReadU64(&identify_cmds_v) ||
	    !sub.ReadU64(&bad_cdbs_v) ||
	    !sub.ReadU64(&backend_errors_v) ||
	    !sub.ReadU64(&tur_v) ||
	    !sub.ReadU64(&inq_v) ||
	    !sub.ReadU64(&rcap_v) ||
	    !sub.ReadU64(&r10_v) ||
	    !sub.ReadU64(&r12_v) ||
	    !sub.ReadU64(&rsense_v) ||
	    !sub.ReadU64(&msense_v) ||
	    !sub.ReadU64(&ssu_v) ||
	    !sub.ReadU64(&prev_v) ||
	    !sub.ReadU64(&rtoc_v) ||
	    !sub.ReadU64(&blocks_read_v) ||
	    !sub.ReadU64(&irq_raises_v) ||
	    !sub.ReadU64(&irq_lowers_v) ||
	    !sub.ReadU64(&blocks_written_v) ||
	    !sub.ReadU64(&write10_cmds_v) ||
	    !sub.ReadU64(&nonbenign_checks_v) ||
	    !sub.ReadU64(&dma_cmds_v) ||
	    !sub.ReadU64(&dma_bytes_v) ||
	    !sub.ExpectEOF())
		return false;

	if (present_v > 1u || awaiting_cdb_v > 1u || xfer_active_v > 1u ||
	    unit_attention_v > 1u || prevent_removal_v > 1u ||
	    irq_pending_v > 1u || irq_asserted_v > 1u ||
	    data_out_active_v > 1u || dma_capable_v > 1u || dma_mode_v > 1u ||
	    warned_v > 1u || mwdma_selected_v > 3u)
		return false;

	/* Allow logical_block_size == 0 only when both the saved block and target
	 * device represent an unconfigured/inert embedded ATAPI slot. */
	const bool unconfigured_saved =
	    base_v == 0u && present_v == 0u && status_v == 0u &&
	    awaiting_cdb_v == 0u && xfer_active_v == 0u && data_out_active_v == 0u &&
	    data_len_v == 0u && bytes_remaining_v == 0u && blocks_left_v == 0u;
	const bool unconfigured_target =
	    this->logical_block_size == 0u && !this->backend.read_block &&
	    !this->backend.write_block && this->backend.block_size == 0u;
	if (logical_block_size_v == 0u) {
		if (!unconfigured_saved || !unconfigured_target)
			return false;
	} else if ((logical_block_size_v != ATAPI_BLOCK_SIZE &&
	            logical_block_size_v != ATAPI_ZIP_BLOCK_SIZE) ||
	           (this->backend.block_size != 0u &&
	            logical_block_size_v != this->backend.block_size)) {
		return false;
	}

	/* SaveState only serializes buf[0..data_len), so a static-payload
	 * continuation (blocks_left == 0 && bytes_remaining != 0) cannot be restored. */
	if (blocks_left_v == 0u && bytes_remaining_v != 0u)
		return false;

	if (data_out_active_v != 0u) {
		if (!this->backend.writable || !this->backend.write_block ||
		    data_len_v == 0u ||
		    (data_len_v % logical_block_size_v) != 0u ||
		    (data_len_v / logical_block_size_v) > blocks_left_v)
			return false;
	}

	/* Commit restored guest state; preserve host backend and IRQ bindings. */
	this->base = base_v;
	this->present = present_v;
	this->error = error_v;
	this->features = features_v;
	this->intr_reason = intr_reason_v;
	this->byte_count_limit = byte_count_limit_v;
	this->device = device_v;
	this->status = status_v;
	this->devctrl = devctrl_v;
	memcpy(this->cdb, cdb_v, sizeof(this->cdb));
	this->cdb_idx = cdb_idx_v;
	this->awaiting_cdb = awaiting_cdb_v;
	memset(this->buf, 0, sizeof(this->buf));
	if (data_len_v > 0)
		memcpy(this->buf, &fifo_buf[0], data_len_v);
	this->data_idx = data_idx_v;
	this->data_len = data_len_v;
	this->bytes_remaining = bytes_remaining_v;
	this->xfer_active = xfer_active_v;
	this->sense_key = sense_key_v;
	this->sense_asc = sense_asc_v;
	this->sense_ascq = sense_ascq_v;
	this->unit_attention = unit_attention_v;
	this->prevent_removal = prevent_removal_v;
	this->media_generation = media_generation_v;
	this->guest_ejects = guest_ejects_v;
	this->cur_lba = cur_lba_v;
	this->blocks_left = blocks_left_v;
	this->irq_pending = irq_pending_v;
	this->irq_asserted = irq_asserted_v;
	this->host_byte_count_limit = host_byte_count_limit_v;
	this->peripheral_type = peripheral_type_v;
	this->logical_block_size = logical_block_size_v;
	this->data_out_active = data_out_active_v;
	this->dma_capable = dma_capable_v;
	this->dma_mode = dma_mode_v;
	this->mwdma_selected = mwdma_selected_v;
	this->warned = warned_v;
	this->warn_what = NULL;
	this->last_bad_opcode = last_bad_opcode_v;
	this->last_start_stop_control = last_start_stop_control_v;
	this->reads = reads_v;
	this->writes = writes_v;
	this->packet_cmds = packet_cmds_v;
	this->identify_cmds = identify_cmds_v;
	this->bad_cdbs = bad_cdbs_v;
	this->backend_errors = backend_errors_v;
	this->test_unit_ready_cmds = tur_v;
	this->inquiry_cmds = inq_v;
	this->read_capacity_cmds = rcap_v;
	this->read10_cmds = r10_v;
	this->read12_cmds = r12_v;
	this->request_sense_cmds = rsense_v;
	this->mode_sense_cmds = msense_v;
	this->start_stop_cmds = ssu_v;
	this->prevent_allow_cmds = prev_v;
	this->read_toc_cmds = rtoc_v;
	this->blocks_read = blocks_read_v;
	this->irq_raises = irq_raises_v;
	this->irq_lowers = irq_lowers_v;
	this->blocks_written = blocks_written_v;
	this->write10_cmds = write10_cmds_v;
	this->nonbenign_checks = nonbenign_checks_v;
	this->dma_cmds = dma_cmds_v;
	this->dma_bytes = dma_bytes_v;
	this->pacing_ready_ns = 0;
	this->pacing_has_last_lba = 0;
	this->pacing_stalls = 0;
	return true;
}
