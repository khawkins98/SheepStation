/*
 *  dev_ata.cpp - Native polled-PIO IDE/ATA MMIO transport implementation.
 *
 *  Register map + protocol: MEASURED (T0-1 corpus oracle-901-ata-transport.log,
 *  milestone §4).  Guest-driver identity + exact command sequence: INFERRED (the
 *  T0-1 rig ran OpenBIOS, not the Mac ROM ATA Manager) — mitigated by implementing
 *  the full standard ATA-4/6 taskfile so any conformant driver works.  Full spec
 *  header + caveats: dev_ata.h.
 *
 *  PROVENANCE: independent implementation against the ATA-4/6 spec; DingusPPC
 *  (GPL-3.0) `hddctrl`/ATA consulted as a behavioural reference only, no code
 *  copied.  PearPC `ide.cc` (GPLv2) was likewise consulted as prior art only.
 */

#include "dev_ata.h"
#include "device_state_codec.h"
#include "ns_2043_pio_observer.h"
#include "rom_identity_digest.hpp"

#include <stdio.h>    // snprintf — formatters only (safe threads, never bus paths)
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include <fcntl.h>    // file backend: open
#include <unistd.h>   // file backend: pread/pwrite/close/lseek
#include <errno.h>    // #2524 host-read-fail receipt

/* Reuses #2043's transport OPEN/CONSUME seam from 0a7f19ba8. Keep stdio
 * outside the MMIO lock: device callbacks only append bounded value records;
 * the CPU observer (or process exit) drains them. Never filter on guest EA. */
static ns2043::Source s_pio_obs = {};
bool ns_2043_pio_armed=false;
bool ns_2043_cdef_armed=false;
uint64_t ns_2043_pio_generation() { return s_pio_obs.generation; }
bool ns_2043_pio_receipt(uint64_t before, ns2043::Receipt *out)
{
	return out && s_pio_obs.fresh(before, *out);
}
void ns_2043_pio_flush()
{
	if (!s_pio_obs.enabled) return;
	for (unsigned i=0; i<s_pio_obs.count; ++i) {
		const ns2043::Event &e=s_pio_obs.events[i];
		const ns2043::Receipt &r=e.receipt;
		fprintf(stderr, "[2043-PIO-SOURCE] site=%s token=%llu generation=%llu "
		        "command=%llu lba=%08x device=%02x offset=%03x width=%u "
		        "value_be=%08x word=%08x content_match=%u pc=UNMEASURED\n",
		        e.kind==1 ? "OPEN" : "CONSUME", (unsigned long long)r.token,
		        (unsigned long long)r.generation, (unsigned long long)r.command,
		        r.lba, r.device, r.offset, r.width, r.value, r.word,
		        r.word==(r.lba==0x9f5eeu ? 0x18cu : 0x604u));
	}
	s_pio_obs.count=0;
}
static void pio_observer_exit()
{
	ns_2043_pio_flush();
	fprintf(stderr, "[2043-PIO-SOURCE] SUMMARY sectors=%llu targets=%llu "
	        "consumed=%llu capped=%llu lost=%llu active=%u "
	        "scope=transport-only store_consumer_join=UNMEASURED\n",
	        (unsigned long long)s_pio_obs.sectors, (unsigned long long)s_pio_obs.targets,
	        (unsigned long long)s_pio_obs.consumed, (unsigned long long)s_pio_obs.capped,
	        (unsigned long long)s_pio_obs.lost, s_pio_obs.active);
}
static void pio_observer_init()
{
	static bool initialized=false;
	if (initialized) return;
	initialized=true;
	const char *e=getenv("NS_M18_2043_PIO_ASSOC");
	const char *c=getenv("NS_M18_2043_CDEF16_PRODUCER");
	const bool w=e && strcmp(e,"1")==0;
	const bool cdef=c && strcmp(c,"1")==0;
	if (w && cdef) fprintf(stderr,"[2043-PIO-SOURCE] REFUSED mutually-exclusive-targets\n");
	s_pio_obs.enabled=w != cdef;
	s_pio_obs.cdef16=cdef;
	ns_2043_cdef_armed=cdef && !w;
	ns_2043_pio_armed=s_pio_obs.enabled;
	if (s_pio_obs.enabled) {
		atexit(pio_observer_exit);
		fprintf(stderr,"[2043-PIO-SOURCE] ARMED lba=%08x length_offset=%03x "
		        "token_cap=8 event_cap=64 read-only\n",
		        cdef ? 0x9f5eeu : 0x9f207u,cdef ? 0xa3u : 0x12eu);
	}
}

// ---------------------------------------------------------------------------
// §2g warning latch (one pending at a time; taking it re-arms — VIA pattern)

static void latch_warn(AtaDevice *d, const char *what)
{
	d->warned = 1;
	if (!d->warn_what)
		d->warn_what = what;
}

const char *AtaTakePendingWarning(AtaDevice *d)
{
	const char *w = d->warn_what;
	d->warn_what = NULL;
	return w;
}

// ---------------------------------------------------------------------------
// #2524 live error receipt. Same contract as dev_atapi.cpp's [ATAPI-ERR]
// block (see its comment for the why, the write(2) choice and the limits):
// error paths only, first ATAPI_ERR_RECEIPT_FIRST_N per class printed, the rest
// counted. Not covered here: guest-driven aborts that never reach the backend
// (READ past end / no backend), which keep their existing aborts counter.

static AtaErrReceiptCounters s_ata_err;
static uint64_t s_ata_printed_read, s_ata_printed_write, s_ata_printed_host_fail,
                s_ata_printed_short, s_ata_printed_srst, s_ata_printed_abort,
                s_ata_printed_abandon, s_ata_printed_unsup, s_ata_printed_irqclr, s_ata_printed_nien,
                s_ata_printed_sleep;
static AtaIRQAckProbeFn s_irq_ack_probe;   // #2604/#2524; contract in dev_ata.h

// Data moved on this channel so far: ATA sectors and ATAPI blocks, read and
// written. Monotonic within one power-on (AtaReset zeroes all four).
static uint64_t channel_io_total(const AtaDevice *d)
{
	return d->sectors_read + d->sectors_written +
	       d->atapi.blocks_read + d->atapi.blocks_written;
}

// #2524 follow-up: a READ/WRITE SECTORS refused for a medium or geometry
// reason. Why: the ATA Manager's response to such a refusal is a retry and,
// after enough of them, a bus reset; before this line a refusal was only the
// aggregate `aborts` count at teardown, which a killed run never prints.
// Deliberately NOT covered: refusals of opcodes this device does not
// implement (unsupported ATA commands, SET FEATURES subcommands, ATA-only
// commands sent to the packet device). Those are the `bad_cmd` class every
// passing boot produces (bad_cmd=8..23 in the 2026-10-19 golden reps), so a
// receipt for them would be noise. This line names the device's refusal; it
// does not say whether the guest retried, gave up, or showed an error.
static void ata_data_abort_receipt(const AtaDevice *d, uint8_t cmd, const char *reason)
{
	s_ata_err.data_aborts++;
	StorageErrReceipt(&s_ata_printed_abort, &s_ata_err.suppressed, "[ATA-ERR]", "abort",
	                  "[ATA-ERR] abort cmd=0x%02x reason=%s lba=%llu dev=%u "
	                  "sec_rd=%llu sec_wr=%llu (count=%llu)",
	                  (unsigned)cmd, reason, (unsigned long long)d->cur_lba,
	                  (unsigned)((d->device & ATA_DEV_DRV) ? 1 : 0),
	                  (unsigned long long)d->sectors_read,
	                  (unsigned long long)d->sectors_written,
	                  (unsigned long long)s_ata_err.data_aborts);
}

// #2524 witness hole 1: a command abandoned mid-transfer. Why: this device
// model completes every command synchronously and never shows BSY, so the
// only way a guest-side ATA Manager timeout can surface on the device is the
// driver giving up on a transfer and issuing the next command (or an SRST,
// which has its own receipt) while data is still pending. Before this line
// that left no trace: exec_command silently overwrote the in-flight state.
// Only medium-data transfers count (READ/WRITE SECTORS, a packet READ(10)/
// READ(12)/WRITE(10) data phase, or a half-sent CDB); a short read of a small
// static reply such as INQUIRY is not counted, so driver bring-up stays quiet.
// What it does NOT establish: why the guest gave up (timeout, retry policy,
// a driver bug), or that the guest then reported an error.
static bool atapi_data_opcode(uint8_t op)
{
	return op == ATAPI_SCSI_READ_10 || op == ATAPI_SCSI_READ_12 || op == ATAPI_SCSI_WRITE_10;
}

static void ata_abandon_receipt(const AtaDevice *d, uint8_t new_cmd)
{
	// next_lba: the next block the device would load (the FIFO already holds
	// the one before it). blocks_left: whole blocks not yet loaded. fifo: bytes
	// loaded but not yet transferred (for packet-cdb, CDB bytes received).
	const char *pending = NULL;
	uint8_t op = d->cur_cmd;
	uint64_t lba = d->cur_lba, left = d->sectors_left;
	uint32_t fifo = d->data_len > d->data_idx ? d->data_len - d->data_idx : 0;
	if (d->cur_cmd == ATA_CMD_READ_SECTORS) {
		pending = "ata-read";
	} else if (d->cur_cmd == ATA_CMD_WRITE_SECTORS) {
		pending = "ata-write";
	} else if (d->cur_cmd == ATA_CMD_READ_DMA || d->cur_cmd == ATA_CMD_READ_DMA_NORET) {
		pending = "ata-read-dma";
		lba = d->dma_start_lba + (d->dma_offset / ATA_SECTOR_SIZE);
		const uint32_t rem = d->dma_total_bytes > d->dma_offset
		    ? d->dma_total_bytes - d->dma_offset : 0;
		left = rem / ATA_SECTOR_SIZE;
		fifo = rem;
	} else if (d->cur_cmd == ATA_CMD_WRITE_DMA || d->cur_cmd == ATA_CMD_WRITE_DMA_NORET) {
		pending = "ata-write-dma";
		lba = d->dma_start_lba + (d->dma_offset / ATA_SECTOR_SIZE);
		const uint32_t rem = d->dma_total_bytes > d->dma_offset
		    ? d->dma_total_bytes - d->dma_offset : 0;
		left = rem / ATA_SECTOR_SIZE;
		fifo = rem;
	} else if (d->cur_cmd == ATA_CMD_PACKET) {
		if (d->atapi_packet_phase) {
			pending = "packet-cdb";
			left = 0;
			fifo = d->data_idx;
		} else if (atapi_data_opcode(d->atapi.cdb[0])) {
			pending = "packet-data";
			op = d->atapi.cdb[0];
			lba = d->atapi.cur_lba;
			left = d->atapi.blocks_left;
			fifo = d->atapi.data_len > d->atapi.data_idx
			    ? d->atapi.data_len - d->atapi.data_idx : 0;
		}
	}
	if (!pending) return;
	s_ata_err.abandons++;
	StorageErrReceipt(&s_ata_printed_abandon, &s_ata_err.suppressed, "[ATA-ERR]", "abandon",
	                  "[ATA-ERR] abandon pending=%s op=0x%02x new_cmd=0x%02x next_lba=%llu "
	                  "blocks_left=%llu fifo=%u dev=%u cmd_seq=%llu (count=%llu)",
	                  pending, (unsigned)op, (unsigned)new_cmd, (unsigned long long)lba,
	                  (unsigned long long)left, (unsigned)fifo,
	                  (unsigned)((d->device & ATA_DEV_DRV) ? 1 : 0),
	                  (unsigned long long)d->command_seq,
	                  (unsigned long long)s_ata_err.abandons);
}

// #2524 witness hole 2: a command refused as unsupported after the channel has
// moved data. Why: the existing abort receipt deliberately skips the bad_cmd
// class (bad_cmd=8..23 at every passing boot's driver bring-up), which also
// hid any recovery command a driver issues mid-run (DEVICE RESET 0x08 to the
// packet device was one, until #2658 accepted it with power commands on).
// Gating on "after I/O" keeps bring-up silent.
// Routine refusals excluded (counted in the exit summary instead), because
// "after I/O" alone does not separate them from recovery: a CD boot reads the
// disc before the drivers configure the bus, so bring-up already counts as
// after I/O. Measured on a passing golden of this branch (2026-10-22,
// /Users/Shared/macemu/dumps/i2524-witness-golden-20261022/logs): every printed
// line was SET FEATURES (0xEF) with feature 0x99 or 0x88 on the ATA disk and
// 0x03 (set transfer mode) on the ATAPI CD, on every boot (bad_cmd=8 per target
// boot, 23 on the installer boot), plus one IDENTIFY DEVICE (0xEC) to the CD
// at ~35 s on the installer boot (the ATA/ATAPI signature probe, which a packet
// device must abort). Refusing SET FEATURES 0x03 was itself a fidelity gap;
// since NS_M18_ATA_POWER_CMDS (#2524) the packet device accepts a PIO mode and
// only DMA modes still reach this path (see packet_set_features()). The same
// change stopped STANDBY IMMEDIATE / CHECK POWER MODE printing here.
// Not established: what the rest of the per-boot refusals were (the rate limit
// hid them); if any are routine they will show up here with their opcode.
static void ata_unsupported_receipt(const AtaDevice *d, uint8_t cmd, bool packet_dev)
{
	if (cmd == ATA_CMD_SET_FEATURES) {
		s_ata_err.setfeatures_refused++;
		return;
	}
	if (packet_dev && cmd == ATA_CMD_IDENTIFY) {
		s_ata_err.identify_on_packet_refused++;
		return;
	}
	const uint64_t io = channel_io_total(d);
	if (io == 0) return;
	s_ata_err.unsupported_after_io++;
	StorageErrReceipt(&s_ata_printed_unsup, &s_ata_err.suppressed, "[ATA-ERR]", "unsupported",
	                  "[ATA-ERR] unsupported-after-io cmd=0x%02x feature=0x%02x dev=%u "
	                  "packet_dev=%u channel_io=%llu cmd_seq=%llu (count=%llu)",
	                  (unsigned)cmd, (unsigned)d->features,
	                  (unsigned)((d->device & ATA_DEV_DRV) ? 1 : 0), (unsigned)packet_dev,
	                  (unsigned long long)io, (unsigned long long)d->command_seq,
	                  (unsigned long long)s_ata_err.unsupported_after_io);
}

void AtaSetIRQAckProbe(AtaIRQAckProbeFn fn)
{
	s_irq_ack_probe = fn;
}

static const char *irq_owner_name(uint8_t owner)
{
	return owner == ATA_IRQ_OWNER_DISK ? "disk" : owner == ATA_IRQ_OWNER_CD ? "cd" : "unknown";
}

// #2604/#2524: called on a Status read that is about to clear a still-asserted
// INTRQ (contract and limits: AtaSetIRQAckProbe in dev_ata.h). The normal ISR
// path IACKs first, so the IDE0 IACK count has moved past the sample taken at
// our rising edge and nothing prints; only a clear with no IACK since that edge
// counts. Read-only: it samples the PIC counters, never changes device state.
static void ata_irq_cleared_before_iack_check(const AtaDevice *d, uint8_t status)
{
	if (!s_irq_ack_probe || !d->irq_iack_known)
		return;
	uint64_t raises = 0, iacks = 0;
	uint32_t pc = 0;
	const char *pc_kind = "none";
	if (!s_irq_ack_probe(&raises, &iacks, &pc, &pc_kind) || iacks != d->irq_iacks_at_raise)
		return;
	s_ata_err.irq_cleared_before_iack++;
	StorageErrReceipt(&s_ata_printed_irqclr, &s_ata_err.suppressed, "[ATA-ERR]",
	                  "irq-cleared-before-iack",
	                  "[ATA-ERR] irq-cleared-before-iack dev=%u pending_owner=%s owner_dev=%u "
	                  "cmd=0x%02x op=0x%02x status=0x%02x pc=%08x pc_kind=%s pic_0d=r:%llu/i:%llu "
	                  "cmd_seq=%llu (count=%llu)",
	                  (unsigned)((d->device & ATA_DEV_DRV) ? 1 : 0),
	                  irq_owner_name(d->irq_owner), (unsigned)d->irq_owner_dev,
	                  (unsigned)d->last_cmd,
	                  (unsigned)(d->last_cmd == ATA_CMD_PACKET ? d->atapi_cdb[0] : 0),
	                  (unsigned)status, (unsigned)pc, pc_kind,
	                  (unsigned long long)raises, (unsigned long long)iacks,
	                  (unsigned long long)d->command_seq,
	                  (unsigned long long)s_ata_err.irq_cleared_before_iack);
}

void AtaErrReceiptSnapshot(AtaErrReceiptCounters *out)
{
	if (out) *out = s_ata_err;
}

void AtaErrReceiptResetForTest(void)
{
	memset(&s_ata_err, 0, sizeof(s_ata_err));
	s_ata_printed_read = s_ata_printed_write = 0;
	s_ata_printed_host_fail = s_ata_printed_short = 0;
	s_ata_printed_srst = s_ata_printed_abort = s_ata_printed_nien = 0;
	s_ata_printed_abandon = s_ata_printed_unsup = 0;
	s_ata_printed_irqclr = s_ata_printed_sleep = 0;
}

// ---------------------------------------------------------------------------
// Reset

// NS_M18_ATA_PER_DEVICE_INTRQ: unset or "1" = per-device INTRQ (default, #2604/
// #2524); "0" = the legacy single channel latch, kept as a permanent rollback
// control (#2606 policy). Anything else is refused with a receipt and stays on.
// The receipt prints once per process (AtaReset also runs on guest restart).
static bool per_device_irq_from_env()
{
	static int printed = 0;
	const char *e = getenv(ATA_ENV_PER_DEVICE_INTRQ);
	bool on = true;
	const char *how = "default";
	if (e && strcmp(e, "0") == 0) { on = false; how = "0"; }
	else if (e && strcmp(e, "1") == 0) { how = "1"; }
	else if (e) { how = NULL; }
	if (!printed) {
		printed = 1;
		if (!how)
			fprintf(stderr, "[ATA-INTRQ] REFUSED " ATA_ENV_PER_DEVICE_INTRQ "=%s "
			        "(want unset, 1 or 0); per-device kept\n", e);
		if (on)
			fprintf(stderr, "[ATA-INTRQ] per-device " ATA_ENV_PER_DEVICE_INTRQ "=%s: "
			        "INTRQ follows the selected device; a Status read clears only that "
			        "device's pending (ATA-4 9.x); =0 restores the shared latch\n",
			        how ? how : "default");
		else
			fprintf(stderr, "[ATA-INTRQ] shared " ATA_ENV_PER_DEVICE_INTRQ "=0: legacy "
			        "single channel latch (rollback)\n");
	}
	return on;
}

void AtaSetPerDeviceIrq(AtaDevice *d, bool per_device)
{
	if (!d) return;
	d->per_device_irq = per_device ? 1 : 0;
}

// NS_M18_ATA_POWER_CMDS: unset or "1" = accept the ATA power command set (#2524,
// default); "0" = refuse it with ABRT exactly as before, a retained rollback
// control (#2606 policy). Packet DEVICE RESET is not in the set and stays
// accepted under "0" (#2661, see packet_device_reset). Anything else is refused with a receipt and stays on.
// The receipt prints once per process (AtaReset also runs on guest restart).
static bool power_cmds_from_env()
{
	static int printed = 0;
	const char *e = getenv(ATA_ENV_POWER_CMDS);
	bool on = true;
	const char *how = "default";
	if (e && strcmp(e, "0") == 0) { on = false; how = "0"; }
	else if (e && strcmp(e, "1") == 0) { how = "1"; }
	else if (e) { how = NULL; }
	if (!printed) {
		printed = 1;
		if (!how)
			fprintf(stderr, "[ATA-PM] REFUSED " ATA_ENV_POWER_CMDS "=%s "
			        "(want unset, 1 or 0); power commands kept on\n", e);
		if (on)
			fprintf(stderr, "[ATA-PM] on " ATA_ENV_POWER_CMDS "=%s: disk accepts "
			        "E0-E3/E5/E6 (+94-99), packet device E0/E1/E5/E6 and SET FEATURES "
			        "03 PIO; SLEEP needs SRST; =0 restores the refusals\n",
			        how ? how : "default");
		else
			fprintf(stderr, "[ATA-PM] off " ATA_ENV_POWER_CMDS "=0: power commands "
			        "refused with ABRT (rollback); packet DEVICE RESET still accepted (#2661)\n");
	}
	return on;
}

void AtaSetPowerCmds(AtaDevice *d, bool on)
{
	if (!d) return;
	d->power_cmds = on ? 1 : 0;
}

// NS_M18_ATAPI_DMA (#2524): unset or "1" = packet DMA on (default on since
// 2026-10-24, maintainer decision); "0" = PIO only, the retained rollback (#2606).
// Anything else is refused with a receipt and falls back to PIO only. The
// receipt prints once per process.
static bool atapi_dma_from_env()
{
	static int printed = 0;
	const char *e = getenv(ATA_ENV_ATAPI_DMA);
	bool on = false;
	const char *how = "default";
	const char *src = "default";
	if (!e) { on = true; }
	else if (strcmp(e, "1") == 0) { on = true; how = "1"; src = ATA_ENV_ATAPI_DMA "=1"; }
	else if (strcmp(e, "0") == 0) { how = "0"; }
	else if (e) { how = NULL; }
	if (!printed) {
		printed = 1;
		if (!how)
			fprintf(stderr, "[ATAPI-DMA] REFUSED " ATA_ENV_ATAPI_DMA "=%s "
			        "(want unset, 0 or 1); PIO only\n", e);
		else if (on)
			fprintf(stderr, "[ATAPI-DMA] on source=%s: CD advertises "
			        "MWDMA0-2; PACKET Features bit 0 moves data through the ATA "
			        "DBDMA channel; " ATA_ENV_ATAPI_DMA "=0 restores PIO only\n", src);
	}
	return on;
}

bool AtaAtapiDmaRequested(void)
{
	return atapi_dma_from_env();
}

void AtaSetAtapiDma(AtaDevice *d, bool on)
{
	if (!d) return;
	d->atapi_dma = on ? 1 : 0;
	d->atapi.dma_capable = d->atapi_dma;
}

// NS_M18_ATA_DISK_DMA (default ATA_DISK_DMA_DEFAULT in dev_ata.h; shared with
// openfirmware_ci.cpp ofci_ata_disk_dma_on()): "1" = fixed-disk Multiword DMA
// 0-2 on; "0" = PIO only; unset follows ATA_DISK_DMA_DEFAULT. Anything else is
// refused with a receipt and stays off. The receipt prints once per process.
static bool disk_dma_from_env()
{
	static int printed = 0;
	const char *e = getenv(ATA_ENV_DISK_DMA);
	bool on = AtaDiskDmaEnvEnabled(e);
	const char *how = "default";
	if (!e) { how = "default"; }
	else if (strcmp(e, "1") == 0) { how = "1"; }
	else if (strcmp(e, "0") == 0) { how = "0"; }
	else { how = NULL; }
	if (!printed && (!how || on)) {
		printed = 1;
		if (!how)
			fprintf(stderr, "[ATA-DISK-DMA] REFUSED " ATA_ENV_DISK_DMA "=%s "
			        "(want unset, 0 or 1); PIO only\n", e);
		else if (on)
			fprintf(stderr, "[ATA-DISK-DMA] on source=" ATA_ENV_DISK_DMA "=%s: "
			        "fixed disk advertises MWDMA0-2; READ/WRITE DMA (0xC8-0xCB) "
			        "moves data through the ATA DBDMA channel\n", how);
	}
	return on;
}

bool AtaDiskDmaRequested(void)
{
	return disk_dma_from_env();
}

void AtaSetDiskDma(AtaDevice *d, bool on)
{
	if (!d) return;
	d->disk_dma = on ? 1 : 0;
}

void AtaBindDmaKick(AtaDevice *d, void (*kick)(void *), void *opaque)
{
	if (!d) return;
	d->dma_kick = kick;
	d->dma_kick_opaque = opaque;
}

void AtaReset(AtaDevice *d, uint32_t base, const AtaBackend *backend)
{
	pio_observer_init();
	if (s_pio_obs.enabled) s_pio_obs.invalidate();
	memset(d, 0, sizeof(*d));
	d->base = base;
	d->per_device_irq = per_device_irq_from_env() ? 1 : 0;
	d->power_cmds = power_cmds_from_env() ? 1 : 0;
	d->atapi_dma = atapi_dma_from_env() ? 1 : 0;
	d->disk_dma = disk_dma_from_env() ? 1 : 0;
	if (backend)
		d->backend = *backend;
	// ATA power-on / post-reset signature: ready + seek complete, no command,
	// empty FIFO.  The ROM KeyLargo AIM's presence predicate requires both
	// DRDY and DSC: (AltStatus & 0x51) == 0x50. POKE-LEDGER #57: faithful
	// device status measured at the real plug-in consumer, not a completion poke.
	d->status = ATA_SR_DRDY | ATA_SR_DSC;
	d->seccount = 1;      // ATA reset signature (count=1, lba=1)
	d->lba_low = 1;
	d->absent_slave_seccount = 1;
	d->absent_slave_lba_low = 1;
	d->absent_slave_lba_mid = 0xff;
	d->absent_slave_lba_high = 0xff;
}

static int file_read_sector(void *opaque, uint64_t lba, uint8_t *buf512);
static int file_write_sector(void *opaque, uint64_t lba, const uint8_t *buf512);
static int file_read_sectors(void *opaque, uint64_t lba, uint32_t count, uint8_t *buf);
static int file_write_sectors(void *opaque, uint64_t lba, uint32_t count, const uint8_t *buf);
static uint8_t *file_backend_batch_buf(const AtaBackend *be);

// Lazily allocated 128 KiB staging buffer for generic (non-file) test backends
// so AtaDevice stays small on the stack and production file backends never
// malloc on the bus path (they reuse AtaFileBackend::batch_buf).
static uint8_t *generic_dma_stage_buf()
{
	static uint8_t *buf = NULL;
	if (!buf)
		buf = (uint8_t *)malloc(256u * ATA_SECTOR_SIZE);
	return buf;
}

static uint8_t *select_dma_stage_buf(const AtaBackend *be, bool for_write)
{
	const bool is_file = for_write
		? (be->write_sector == file_write_sector && be->opaque != NULL)
		: (be->read_sector == file_read_sector && be->opaque != NULL);
	if (is_file)
		return file_backend_batch_buf(be);
	return generic_dma_stage_buf();
}

// Cancel any in-flight fixed-disk DMA command, discarding uncommitted staged
// write bytes without touching the host medium.
static void cancel_disk_dma(AtaDevice *d)
{
	d->dma_active = 0;
	d->dma_stage_buf = NULL;
	d->dma_total_bytes = 0;
	d->dma_offset = 0;
}

// Flush any whole sectors buffered in an active per-command WRITE SECTORS
// batch and clear all per-command batch state. Called on command abandon,
// SRST, drive-select switch, or slave detach/eject so partial multi-sector
// transfers leave the exact same on-disk bytes as unbatched per-sector writes.
static void flush_pending_write_batch(AtaDevice *d)
{
	if (d->batch_is_write && d->batch_sector_idx > 0) {
		const AtaBackend *be = d->batch_dev ? &d->slave_backend : &d->backend;
		if (be->write_sector == file_write_sector && be->opaque) {
			if (file_write_sectors(be->opaque, d->batch_start_lba,
			                       d->batch_sector_idx,
			                       file_backend_batch_buf(be)) == 0)
				d->batch_write_syscalls++;
		}
	}
	d->batch_count = 0;
	d->batch_sector_idx = 0;
	d->batch_is_write = 0;
	d->batch_dev = 0;
}

void AtaFlushPendingWrites(AtaDevice *d)
{
	if (!d) return;
	flush_pending_write_batch(d);
}

static void cancel_slave_disk_dma(AtaDevice *d)
{
	if (d->dma_active && d->dma_dev == 1) {
		cancel_disk_dma(d);
		d->cur_cmd = 0;
		d->sectors_left = 0;
		d->status &= (uint8_t)~ATA_SR_DRQ;
	}
}

void AtaBindSlaveBackend(AtaDevice *d, const AtaBackend *backend)
{
	if (!d) return;
	flush_pending_write_batch(d);
	cancel_slave_disk_dma(d);
	d->slave_backend = {};
	d->slave_present = backend && backend->read_sector;
	if (d->slave_present) d->slave_backend = *backend;
}

void AtaConfigureRemovableSlave(AtaDevice *d, const AtaBackend *backend)
{
	if (!d) return;
	flush_pending_write_batch(d);
	cancel_slave_disk_dma(d);
	// The drive remains a populated ATA target after eject. Conflating device
	// presence with medium presence makes the next IDENTIFY look like an absent
	// slave and prevents an OS from noticing a later insertion.
	d->slave_backend = {};
	d->slave_present = 1;
	d->slave_removable = 1;
	d->slave_media_present = backend && backend->read_sector;
	if (d->slave_media_present) d->slave_backend = *backend;
}

void AtaSetRemovableSlaveMedia(AtaDevice *d, const AtaBackend *backend)
{
	if (!d || !d->slave_removable) return;
	flush_pending_write_batch(d);
	cancel_slave_disk_dma(d);
	d->slave_backend = {};
	d->slave_media_present = backend && backend->read_sector;
	if (d->slave_media_present) d->slave_backend = *backend;
	// ATA/ATAPI-5 reports MC only for insertion, once, through GET MEDIA STATUS.
	// Eject is represented by NM; claiming MC on both edges confuses the two
	// distinct observations and can make old drivers repeatedly rescan no media.
	d->slave_media_changed = d->slave_media_present ? 1 : 0;
}

void AtaBindAtapiBackend(AtaDevice *d, const AtapiBackend *backend)
{
	AtaConfigureAtapi(d, backend, false);
}

void AtaConfigureAtapi(AtaDevice *d, const AtapiBackend *backend, bool slave)
{
	if (!d) return;
	AtapiReset(&d->atapi, backend);
	d->atapi.dma_capable = d->atapi_dma;   // #2524: advertisement follows the flag
	d->atapi_present = 1;
	d->atapi_device = slave ? ATA_DEV_DRV : 0;
	if ((d->device & ATA_DEV_DRV) == d->atapi_device) {
		// QEMU mac99 ATAPI probe readback after selecting device 0:
		// SC/SN=01/01, Cylinder Low/High=14/eb.
		d->seccount = d->lba_low = 1;
		d->lba_mid = 0x14;
		d->lba_high = 0xeb;
	}
}

static void update_irq(AtaDevice *d);
static void signal_atapi_media_irq(AtaDevice *d);


void AtaSetAtapiMedia(AtaDevice *d, const AtapiBackend *backend)
{
	if (!d || !d->atapi_present) return;
	AtapiSetMedia(&d->atapi, backend);
	// Per-device mode: the packet core's own pending flag is consumed here; the
	// notification travels as media_irq_pending instead (see signal_atapi_media_irq),
	// so it cannot later re-raise the CD's INTRQ a second time from a stale bit.
	if (d->per_device_irq)
		d->atapi.irq_pending = 0;
	// The embedded packet device has no separately bound IRQ output. If a master
	// command already owns the shared line, folding this asynchronous event into
	// that level loses it when Mac OS acknowledges only the disk completion. A
	// continuously wired-OR line is worse for this guest: #513 measured that it
	// services the selected master forever without polling the packet slave.
	// Defer only the notification edge; media + UNIT ATTENTION are live now.
	if (d->cur_cmd || d->irq_pending) {
		d->atapi_media_irq_deferred = 1;
		return;
	}
	signal_atapi_media_irq(d);
}

static inline bool atapi_selected(const AtaDevice *d)
{
	return d->atapi_present && (d->device & ATA_DEV_DRV) == d->atapi_device;
}

// Mirror the packet device's current phase onto the shared ATA taskfile.  The
// KeyLargo driver does not talk to AtapiDevice directly: Sector Count is the
// ATAPI interrupt-reason register, and LBA Mid/High are the packet byte count.
// Keeping only the outer Status in sync leaves a completed TEST UNIT READY
// looking like another command phase, so the guest repeats it forever.
static void sync_atapi_taskfile(AtaDevice *d)
{
	d->status = d->atapi.status;
	d->error = d->atapi.error;
	d->seccount = d->atapi.intr_reason;
	d->lba_mid = (uint8_t)d->atapi.byte_count_limit;
	d->lba_high = (uint8_t)(d->atapi.byte_count_limit >> 8);
}

static void atapi_note_presence_probe(AtaDevice *d, uint32_t off, uint8_t value)
{
	if (!atapi_selected(d)) return;
	static const uint8_t regs[] = {
		ATA_REG_SECCOUNT, ATA_REG_LBA_LOW, ATA_REG_SECCOUNT,
		ATA_REG_LBA_LOW, ATA_REG_SECCOUNT, ATA_REG_LBA_LOW
	};
	static const uint8_t values[] = { 0x55, 0xaa, 0xaa, 0x55, 0x55, 0xaa };
	const uint8_t step = d->atapi_probe_step;
	if (step < sizeof(regs) && off == regs[step] && value == values[step]) {
		d->atapi_probe_step++;
		if (d->atapi_probe_step == sizeof(regs))
			d->status = 0; // QEMU mac99 ATAPI status after the complete 55/aa probe.
	} else {
		d->atapi_probe_step = (off == regs[0] && value == values[0]) ? 1 : 0;
	}
}

static inline const AtaBackend *active_backend(const AtaDevice *d)
{
	return (d->device & ATA_DEV_DRV) && d->slave_present ? &d->slave_backend : &d->backend;
}

static inline bool removable_slave_selected(const AtaDevice *d)
{
	return (d->device & ATA_DEV_DRV) && d->slave_present && d->slave_removable &&
	       !atapi_selected(d);
}

static inline bool selected_medium_absent(const AtaDevice *d)
{
	return removable_slave_selected(d) && !d->slave_media_present;
}

void AtaBindIRQOutput(AtaDevice *d, AtaIRQOutputFn fn, void *opaque)
{
	d->irq_fn = fn;
	d->irq_opaque = opaque;
}

static void update_irq(AtaDevice *d)
{
	const bool asserted = d->irq_pending && !(d->devctrl & ATA_DC_NIEN);
	if ((bool)d->irq_asserted == asserted)
		return;
	d->irq_asserted = asserted ? 1 : 0;
	if (asserted)
		d->irq_raises++;
	else
		d->irq_lowers++;
	if (asserted) {
		// #2604/#2524 receipt: sample the IDE0 IACK count at this rising edge.
		// Taken before irq_fn so no IACK can be attributed to an earlier edge.
		uint64_t r = 0, i = 0;
		uint32_t pc = 0;
		const char *kind = NULL;
		d->irq_iack_known = s_irq_ack_probe && s_irq_ack_probe(&r, &i, &pc, &kind);
		d->irq_iacks_at_raise = d->irq_iack_known ? i : 0;
	}
	if (d->irq_fn)
		d->irq_fn(d->irq_opaque, asserted);
}

/* #2604/#2524 per-device INTRQ (default; NS_M18_ATA_PER_DEVICE_INTRQ=0 restores
 * the legacy latch).
 *
 * WHY (contract): ATA-4 §9 (and ATA/ATAPI-5/6 "INTRQ") keeps an interrupt-pending
 * state per DEVICE. Only the selected device drives INTRQ (unselected or nIEN=1:
 * released); reading THAT device's Status register clears its pending; an
 * unselected device keeps its pending and drives INTRQ again once reselected.
 * The legacy model kept one channel-wide latch: a Status read with EITHER device
 * selected cleared it, and a DEVICE write neither parked nor restored anything.
 * Source 0x0d is level-sensitive, so the OpenPIC pending bit follows the line.
 *
 * WHY (failure it prevents): our commands complete synchronously, so INTRQ is
 * raised at the command write (or last data word). Had the guest selected the
 * other device and read its Status before taking the interrupt, the legacy latch
 * dropped the completion for good, and a lost completion is a permanent hang:
 * 2026-10-23 Phase 1 dropped one INTRQ edge and 6 of 7 boots parked forever (no
 * srst recovery), including golden01's exact #2604 shape at the 74th edge
 * (/Users/Shared/macemu/dumps/ata-intrq-20261023/RESULTS.md).
 *
 * WHAT IT DOES NOT ESTABLISH: that this swallow caused #2604 or #2524. The same
 * Phase 1 census saw 0 Status reads (either device) and 0 device switches between
 * a raise and its IACK in 119,028 windows on both topologies; the installer copy
 * was not measured. QEMU (the oracle, hw/ide/core.c) does NOT model this: it has
 * one bus IRQ lowered by any Status read. This follows the ATA spec, not QEMU.
 *
 * DELIBERATE LIMITS, keep them:
 *  - The same-device swallow stays: a Status read of the selected device before
 *    the IACK clears its own pending. That is the hardware contract.
 *  - The host media-change notification (#657) is NOT a device pending: it is a
 *    channel-level edge (media_irq_pending) cleared by the next Status read of
 *    either device, exactly as before, because #513 measured that the guest does
 *    not poll the packet slave on its own.
 *  - Command completions are attributed to the device selected at completion,
 *    which is the device the command was written to (no overlapped commands). */
static inline unsigned selected_index(const AtaDevice *d)
{
	return (d->device & ATA_DEV_DRV) ? 1u : 0u;
}

static void recompute_irq(AtaDevice *d)
{
	if (d->per_device_irq)
		d->irq_pending = (d->dev_irq_pending[selected_index(d)] || d->media_irq_pending) ? 1 : 0;
	update_irq(d);
}

// `owner` is observation only (#2604/#2524 receipt, #2613): who the asserted
// line belongs to. Command completions signal synchronously while their device
// is selected; the asynchronous media paths name the CD. In per-device mode the
// owner is also refreshed when a reselect re-drives a parked pending, so the
// receipt's IACK sample and owner always describe the edge actually on the line.
static void signal_irq_owner(AtaDevice *d, uint8_t owner, uint8_t owner_dev)
{
	d->irq_owner = owner;
	d->irq_owner_dev = owner_dev;
	if (d->per_device_irq)
		d->dev_irq_pending[selected_index(d)] = 1;
	else
		d->irq_pending = 1;
	recompute_irq(d);
}

static void signal_irq(AtaDevice *d)
{
	signal_irq_owner(d, atapi_selected(d) ? ATA_IRQ_OWNER_CD : ATA_IRQ_OWNER_DISK,
	                 selected_index(d));
}

// Status-register read (never AltStatus): acknowledges the selected device only.
static void clear_irq(AtaDevice *d)
{
	if (d->per_device_irq) {
		d->dev_irq_pending[selected_index(d)] = 0;
		d->media_irq_pending = 0;
	} else {
		d->irq_pending = 0;
	}
	recompute_irq(d);
}

// Software reset resets BOTH devices on the cable: no pending survives it.
static void clear_all_irq(AtaDevice *d)
{
	d->dev_irq_pending[0] = d->dev_irq_pending[1] = 0;
	d->media_irq_pending = 0;
	d->irq_pending = 0;
	update_irq(d);
}

// Embedded packet core -> this channel. AtapiDevice has no IRQ output of its own
// here; in per-device mode its flag is consumed into the CD's pending so the two
// can never disagree (legacy mode re-raised from the stale inner flag on every
// later CD data word after a cross-device Status read had cleared the channel).
static void fold_atapi_irq(AtaDevice *d)
{
	if (!d->atapi.irq_pending)
		return;
	if (!d->per_device_irq) {
		signal_irq(d);                // legacy: unchanged, inner flag left as is
		return;
	}
	d->atapi.irq_pending = 0;
	d->irq_owner = ATA_IRQ_OWNER_CD;
	d->irq_owner_dev = d->atapi_device ? 1 : 0;
	d->dev_irq_pending[d->irq_owner_dev] = 1;
	recompute_irq(d);
}

static void signal_atapi_media_irq(AtaDevice *d)
{
	if (!d->per_device_irq) {
		signal_irq_owner(d, ATA_IRQ_OWNER_CD, d->atapi_device ? 1 : 0);
		return;
	}
	d->irq_owner = ATA_IRQ_OWNER_CD;
	d->irq_owner_dev = d->atapi_device ? 1 : 0;
	d->media_irq_pending = 1;
	recompute_irq(d);
}

static void signal_deferred_atapi_media_if_idle(AtaDevice *d)
{
	if (!d->atapi_media_irq_deferred || d->cur_cmd || d->irq_pending)
		return;
	d->atapi_media_irq_deferred = 0;
	// This is the original asynchronous media event, delayed only until the
	// competing command releases the shared channel. A fresh transition lets
	// the guest distinguish it from the master completion it just consumed.
	signal_atapi_media_irq(d);
}

// ---------------------------------------------------------------------------
// IDENTIFY DEVICE block construction (ATA-4/6 word layout).
//
// Words are laid into the byte buffer little-endian (byte[2n]=low, byte[2n+1]=high)
// so the LE Data-port readback (AtaRead) yields the intended word values.  ATA
// strings (model/serial) are byte-swapped within each word per the spec: char[2n]
// occupies the HIGH byte of the word.  With LE storage that means the byte stream
// carries char[2n+1] then char[2n].

static void put_word(uint8_t *buf, unsigned word_index, uint16_t v)
{
	buf[word_index * 2 + 0] = (uint8_t)(v & 0xFF);         // low byte
	buf[word_index * 2 + 1] = (uint8_t)((v >> 8) & 0xFF);  // high byte
}

// ATA string: space-padded, char[2n] in the high byte of each 16-bit word.
static void put_ata_string(uint8_t *buf, unsigned word_index, unsigned nwords,
                           const char *s)
{
	for (unsigned w = 0; w < nwords; w++) {
		char c0 = *s ? *s++ : ' ';   // high byte
		char c1 = *s ? *s++ : ' ';   // low byte
		put_word(buf, word_index + w, (uint16_t)(((uint8_t)c0 << 8) | (uint8_t)c1));
	}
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

static void build_identify(AtaDevice *d)
{
	uint8_t *b = d->buf;
	memset(b, 0, ATA_SECTOR_SIZE);

	const AtaBackend *be = active_backend(d);
	uint64_t total = be->total_sectors;
	// Fabricated CHS geometry (legacy fields; LBA is authoritative below).
	uint32_t heads = 16, spt = 63;
	uint32_t cyls = (uint32_t)(total / (heads * spt));
	if (cyls > 65535) cyls = 65535;

	const bool removable = removable_slave_selected(d);
	put_word(b, 0, removable ? 0x0080 : 0x0040); // word 0 bit 7: removable medium
	put_word(b, 1, (uint16_t)cyls);         // logical cylinders
	put_word(b, 3, (uint16_t)heads);        // logical heads
	put_word(b, 6, (uint16_t)spt);          // sectors per track
	put_ata_string(b, 10, 10, "SS-ATA-0001");        // serial number (20 bytes)
	put_ata_string(b, 23, 4,  "1.0");                // firmware revision (8 bytes)
	put_ata_string(b, 27, 20, removable ? "NEWSHEEP REMOVABLE ATA DISK"
	                                      : "SHEEPSHAVER NATIVE ATA DISK");
	put_word(b, 47, 0x8000 | 1);            // max sectors per READ/WRITE MULTIPLE
	put_word(b, 49, 0x0200);                // capabilities: LBA supported (bit 9)
	// Words 60-61: total user-addressable sectors (LBA28), 32-bit little-word-first.
	uint32_t lba28 = (total > 0x0FFFFFFFu) ? 0x0FFFFFFFu : (uint32_t)total;
	put_word(b, 60, (uint16_t)(lba28 & 0xFFFF));
	put_word(b, 61, (uint16_t)((lba28 >> 16) & 0xFFFF));
	if (d->disk_dma && !removable) {
		// NS_M18_ATA_DISK_DMA=1: advertise Multiword DMA 0-2 and PIO 3-4
		// timing words (120 ns = 0x0078), keeping Ultra DMA (word 88) off.
		const uint8_t sel = d->disk_mwdma_selected[selected_index(d)];
		const uint16_t w63 = (uint16_t)(0x0007u | (sel ? (1u << (sel - 1u + 8u)) : 0u));
		put_word(b, 49, 0x0300);            // LBA (bit 9) + DMA (bit 8)
		put_word(b, 53, 0x0002);            // words 64-70 valid (bit 1)
		put_word(b, 63, w63);               // MWDMA 0-2 supported + selected
		put_word(b, 64, 0x0003);            // PIO modes 3 and 4 supported
		put_word(b, 65, 0x0078);            // min MWDMA cycle time (120 ns)
		put_word(b, 66, 0x0078);            // recommended MWDMA cycle time
		put_word(b, 67, 0x0078);            // min PIO cycle time w/o IORDY
		put_word(b, 68, 0x0078);            // min PIO cycle time with IORDY
		put_word(b, 88, 0x0000);            // no Ultra DMA
	}
	if (removable) {
		// ATA/ATAPI-5 words 82/83 advertise both removable-media protocols,
		// while words 85/86 report which mutually exclusive protocol is active.
		// Word 127's 01b signature is a second, mandatory MSN support indicator;
		// omitting it can make an OS correctly ignore otherwise plausible bits.
		put_word(b, 80, (1u << 5) | (1u << 4)); // ATA/ATAPI-5, retaining ATA-4 compatibility
		put_word(b, 82, 1u << 2);
		put_word(b, 83, (1u << 14) | (1u << 12) | (1u << 4));
		put_word(b, 85, d->slave_media_status_enabled ? 0 : (1u << 2));
		put_word(b, 86, (d->slave_media_status_enabled ? (1u << 4) : 0u) | (1u << 12));
		put_word(b, 87, 1u << 14);
		put_word(b, 127, 0x0001);
	} else {
		put_word(b, 83, (1u << 14) | (1u << 12)); // word 83 bit 14 required, bit 12 = FLUSH CACHE
		put_word(b, 86, (1u << 12));              // word 86 bit 12 = FLUSH CACHE enabled
	}

	d->data_idx = 0;
	d->data_len = ATA_SECTOR_SIZE;
	d->is_write_xfer = 0;
}

// ---------------------------------------------------------------------------
// Sector transfer helpers

static uint64_t latch_lba(const AtaDevice *d)
{
	// LBA28: bits 27..24 come from device[3:0]; 23..0 from the LBA regs.
	return ((uint64_t)(d->device & 0x0Fu) << 24) |
	       ((uint64_t)d->lba_high << 16) |
	       ((uint64_t)d->lba_mid  << 8) |
	       ((uint64_t)d->lba_low);
}

// Resolve the taskfile's selected sector in either LBA28 or legacy CHS mode.
// INITIALIZE DEVICE PARAMETERS supplies the active CHS heads/sectors values.
// This is the ATA/QEMU formula used by the working Core99 oracle:
//   ((cylinder * heads) + head) * sectors_per_track + (sector - 1)
// Sector numbers are one-based; invalid or uninitialized geometry is rejected.
static bool latch_sector(const AtaDevice *d, uint64_t *sector_out)
{
	if (d->device & ATA_DEV_LBA) {
		*sector_out = latch_lba(d);
		return true;
	}

	const uint32_t heads = d->active_heads;
	const uint32_t sectors = d->active_sectors_per_track;
	const uint32_t head = d->device & 0x0fu;
	const uint32_t sector = d->lba_low;
	const uint32_t cylinder = ((uint32_t)d->lba_high << 8) | d->lba_mid;
	if (!heads || !sectors || head >= heads || !sector || sector > sectors)
		return false;

	*sector_out = (((uint64_t)cylinder * heads) + head) * sectors + (sector - 1u);
	return true;
}

// Load the next READ sector into the FIFO.  Sets ERR on out-of-range / backend fail.
static void load_read_sector(AtaDevice *d)
{
	if (s_pio_obs.enabled) s_pio_obs.invalidate();
	if (!d->batch_is_write && d->batch_count > 0 && d->batch_sector_idx < d->batch_count) {
		const AtaBackend *be = d->batch_dev ? &d->slave_backend : &d->backend;
		memcpy(d->buf,
		       file_backend_batch_buf(be) + (size_t)d->batch_sector_idx * ATA_SECTOR_SIZE,
		       ATA_SECTOR_SIZE);
		d->batch_sector_idx++;
		d->data_idx = 0;
		d->data_len = ATA_SECTOR_SIZE;
		if (s_pio_obs.enabled)
			s_pio_obs.open((uintptr_t)d, d->cur_lba, d->device, d->command_seq, d->buf);
		d->sectors_read++;
		if ((d->device & ATA_DEV_DRV) && d->slave_present)
			d->present_slave_sectors_read++;
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_ERR)) |
		                      ATA_SR_DRQ | ATA_SR_DRDY);
		signal_irq(d);
		return;
	}
	const AtaBackend *be = active_backend(d);
	if (selected_medium_absent(d) || d->cur_lba >= be->total_sectors || !be->read_sector) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = selected_medium_absent(d) ? ATA_ER_NM : ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->aborts++;
		ata_data_abort_receipt(d, ATA_CMD_READ_SECTORS,
		                       selected_medium_absent(d) ? "no-medium" :
		                       !be->read_sector ? "no-backend" : "past-end");
		latch_warn(d, "ata: READ SECTORS past end of medium / no backend");
		signal_irq(d);
		return;
	}
	if (be->read_sector(be->opaque, d->cur_lba, d->buf) != 0) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->backend_errors++;
		s_ata_err.read_errors++;
		StorageErrReceipt(&s_ata_printed_read, &s_ata_err.suppressed, "[ATA-ERR]",
		                  "read-error",
		                  "[ATA-ERR] read-error lba=%llu dev=%u sectors_left=%u "
		                  "sec_rd=%llu (count=%llu)",
		                  (unsigned long long)d->cur_lba, (unsigned)((d->device & ATA_DEV_DRV) ? 1 : 0),
		                  (unsigned)d->sectors_left, (unsigned long long)d->sectors_read,
		                  (unsigned long long)s_ata_err.read_errors);
		latch_warn(d, "ata: backend read_sector failed");
		signal_irq(d);
		return;
	}
	d->data_idx = 0;
	d->data_len = ATA_SECTOR_SIZE;
	if (s_pio_obs.enabled)
		s_pio_obs.open((uintptr_t)d, d->cur_lba, d->device, d->command_seq, d->buf);
	d->sectors_read++;
	if ((d->device & ATA_DEV_DRV) && d->slave_present)
		d->present_slave_sectors_read++;
	d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_ERR)) |
	                      ATA_SR_DRQ | ATA_SR_DRDY);
	signal_irq(d);
}

// Begin a READ SECTORS command: latch LBA + count, serve the first sector.
static void cmd_read_sectors(AtaDevice *d)
{
	d->read_cmds++;
	uint64_t sector;
	if (!latch_sector(d, &sector)) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->cur_cmd = 0;
		d->aborts++;
		ata_data_abort_receipt(d, ATA_CMD_READ_SECTORS, "bad-chs");
		latch_warn(d, "ata: READ SECTORS with invalid CHS geometry - aborted");
		signal_irq(d);
		return;
	}
	uint32_t count = d->seccount ? d->seccount : 256u;   // 0 => 256 sectors
	d->cur_lba = sector;
	d->sectors_left = count - 1;      // one served immediately below
	d->cur_cmd = ATA_CMD_READ_SECTORS;
	d->is_write_xfer = 0;
	// #3242: batch multi-sector reads on the file backend into a single pread()
	// when the entire command fits within total_sectors. Out-of-range transfers
	// fall back to sector-by-sector reads so exact past-end abort LBA semantics
	// remain unchanged.
	const AtaBackend *be = active_backend(d);
	if (count > 1 && !selected_medium_absent(d) &&
	    be->read_sector == file_read_sector && be->opaque &&
	    sector <= be->total_sectors && count <= be->total_sectors - sector) {
		if (file_read_sectors(be->opaque, sector, count, file_backend_batch_buf(be)) == 0) {
			d->batch_read_syscalls++;
			d->batch_start_lba = sector;
			d->batch_count = count;
			d->batch_sector_idx = 0;
			d->batch_is_write = 0;
			d->batch_dev = (uint8_t)selected_index(d);
		}
	}
	load_read_sector(d);
	if (d->cur_cmd)                   // still live (no error) => advance for next
		d->cur_lba++;
}

// Begin a WRITE SECTORS command: latch LBA + count, open the FIFO for a drain.
static void cmd_write_sectors(AtaDevice *d)
{
	d->write_cmds++;
	const AtaBackend *be = active_backend(d);
	if (selected_medium_absent(d) || be->read_only || !be->write_sector) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = selected_medium_absent(d) ? ATA_ER_NM : ATA_ER_ABRT;
		d->cur_cmd = 0;
		d->aborts++;
		ata_data_abort_receipt(d, ATA_CMD_WRITE_SECTORS,
		                       selected_medium_absent(d) ? "no-medium" :
		                       be->read_only ? "read-only" : "no-backend");
		latch_warn(d, "ata: WRITE SECTORS on read-only medium - aborted");
		signal_irq(d);
		return;
	}
	uint64_t sector;
	if (!latch_sector(d, &sector)) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->cur_cmd = 0;
		d->aborts++;
		ata_data_abort_receipt(d, ATA_CMD_WRITE_SECTORS, "bad-chs");
		latch_warn(d, "ata: WRITE SECTORS with invalid CHS geometry - aborted");
		signal_irq(d);
		return;
	}
	uint32_t count = d->seccount ? d->seccount : 256u;
	d->cur_lba = sector;
	d->sectors_left = count - 1;
	d->cur_cmd = ATA_CMD_WRITE_SECTORS;
	d->is_write_xfer = 1;
	d->data_idx = 0;
	d->data_len = ATA_SECTOR_SIZE;
	// #3242: stage contiguous multi-sector writes on the file backend into one
	// synchronous pwrite() at command completion (no cross-command caching).
	if (count > 1 && be->write_sector == file_write_sector && be->opaque &&
	    sector <= be->total_sectors && count <= be->total_sectors - sector) {
		d->batch_start_lba = sector;
		d->batch_count = count;
		d->batch_sector_idx = 0;
		d->batch_is_write = 1;
		d->batch_dev = (uint8_t)selected_index(d);
	}
	d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_ERR)) |
	                      ATA_SR_DRQ | ATA_SR_DRDY);
}

// Begin a fixed-disk READ DMA (0xC8/0xC9) command: validate medium, CHS/LBA,
// and full-range bounds; stage all `count` sectors; arm DMARQ without INTRQ
// and kick a DBDMA channel that may already be RUNning.
static void cmd_read_dma(AtaDevice *d, uint8_t cmd)
{
	d->read_dma_cmds++;
	const AtaBackend *be = active_backend(d);
	if (selected_medium_absent(d) || !be->read_sector) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = selected_medium_absent(d) ? ATA_ER_NM : ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->aborts++;
		d->disk_dma_aborts++;
		ata_data_abort_receipt(d, cmd, selected_medium_absent(d) ? "no-medium" : "no-backend");
		latch_warn(d, "ata: READ DMA with no medium / no backend - aborted");
		signal_irq(d);
		return;
	}
	uint64_t sector = 0;
	if (!latch_sector(d, &sector)) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->aborts++;
		d->disk_dma_aborts++;
		ata_data_abort_receipt(d, cmd, "bad-chs");
		latch_warn(d, "ata: READ DMA with invalid CHS geometry - aborted");
		signal_irq(d);
		return;
	}
	const uint32_t count = d->seccount ? (uint32_t)d->seccount : 256u;
	d->cur_lba = sector;
	if (sector >= be->total_sectors || count > be->total_sectors - sector) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->aborts++;
		d->disk_dma_aborts++;
		ata_data_abort_receipt(d, cmd, "past-end");
		latch_warn(d, "ata: READ DMA past end of medium - aborted");
		signal_irq(d);
		return;
	}
	uint8_t *stage = select_dma_stage_buf(be, false);
	if (!stage) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->backend_errors++;
		d->disk_dma_aborts++;
		latch_warn(d, "ata: READ DMA staging buffer unavailable");
		signal_irq(d);
		return;
	}
	bool read_ok = false;
	if (be->read_sector == file_read_sector && be->opaque) {
		if (file_read_sectors(be->opaque, sector, count, stage) == 0) {
			d->batch_read_syscalls++;
			read_ok = true;
		}
	} else {
		read_ok = true;
		for (uint32_t i = 0; i < count; i++) {
			if (be->read_sector(be->opaque, sector + i,
			                    stage + (size_t)i * ATA_SECTOR_SIZE) != 0) {
				read_ok = false;
				break;
			}
		}
	}
	if (!read_ok) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->backend_errors++;
		d->disk_dma_aborts++;
		s_ata_err.read_errors++;
		StorageErrReceipt(&s_ata_printed_read, &s_ata_err.suppressed, "[ATA-ERR]",
		                  "read-error",
		                  "[ATA-ERR] read-error lba=%llu dev=%u sectors_left=%u "
		                  "sec_rd=%llu (count=%llu)",
		                  (unsigned long long)sector, (unsigned)selected_index(d),
		                  (unsigned)count, (unsigned long long)d->sectors_read,
		                  (unsigned long long)s_ata_err.read_errors);
		latch_warn(d, "ata: READ DMA backend read failed");
		signal_irq(d);
		return;
	}
	d->sectors_left = count;
	d->cur_cmd = cmd;
	d->is_write_xfer = 0;
	d->data_idx = 0;
	d->data_len = 0;
	d->dma_active = 1;
	d->dma_dev = (uint8_t)selected_index(d);
	d->dma_start_lba = sector;
	d->dma_total_bytes = count * ATA_SECTOR_SIZE;
	d->dma_offset = 0;
	d->dma_stage_buf = stage;
	d->status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ;
	// No INTRQ yet: DMARQ drives DBDMA; a single INTRQ fires when all bytes move.
	if (d->dma_kick)
		d->dma_kick(d->dma_kick_opaque);
}

// Begin a fixed-disk WRITE DMA (0xCA/0xCB) command: validate medium, write
// permission, CHS/LBA, and full-range bounds; arm staging without touching the
// host disk until exact full completion; kick a RUNning DBDMA channel.
static void cmd_write_dma(AtaDevice *d, uint8_t cmd)
{
	d->write_dma_cmds++;
	const AtaBackend *be = active_backend(d);
	if (selected_medium_absent(d) || be->read_only || !be->write_sector) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = selected_medium_absent(d) ? ATA_ER_NM : ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->aborts++;
		d->disk_dma_aborts++;
		ata_data_abort_receipt(d, cmd,
		                       selected_medium_absent(d) ? "no-medium" :
		                       be->read_only ? "read-only" : "no-backend");
		latch_warn(d, "ata: WRITE DMA on read-only / absent medium - aborted");
		signal_irq(d);
		return;
	}
	uint64_t sector = 0;
	if (!latch_sector(d, &sector)) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->aborts++;
		d->disk_dma_aborts++;
		ata_data_abort_receipt(d, cmd, "bad-chs");
		latch_warn(d, "ata: WRITE DMA with invalid CHS geometry - aborted");
		signal_irq(d);
		return;
	}
	const uint32_t count = d->seccount ? (uint32_t)d->seccount : 256u;
	d->cur_lba = sector;
	if (sector >= be->total_sectors || count > be->total_sectors - sector) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->aborts++;
		d->disk_dma_aborts++;
		ata_data_abort_receipt(d, cmd, "past-end");
		latch_warn(d, "ata: WRITE DMA past end of medium - aborted");
		signal_irq(d);
		return;
	}
	uint8_t *stage = select_dma_stage_buf(be, true);
	if (!stage) {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->backend_errors++;
		d->disk_dma_aborts++;
		latch_warn(d, "ata: WRITE DMA staging buffer unavailable");
		signal_irq(d);
		return;
	}
	d->sectors_left = count;
	d->cur_cmd = cmd;
	d->is_write_xfer = 0;
	d->data_idx = 0;
	d->data_len = 0;
	d->dma_active = 2;
	d->dma_dev = (uint8_t)selected_index(d);
	d->dma_start_lba = sector;
	d->dma_total_bytes = count * ATA_SECTOR_SIZE;
	d->dma_offset = 0;
	d->dma_stage_buf = stage;
	d->status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ;
	// Do NOT touch host disk yet: staged bytes commit atomically only on exact
	// full completion. No INTRQ yet.
	if (d->dma_kick)
		d->dma_kick(d->dma_kick_opaque);
}

// ATA-3 INITIALIZE DEVICE PARAMETERS (0x91).  The command selects the active
// legacy CHS geometry from Device/Head[3:0] and Sector Count; LBA transfers are
// unaffected.  QEMU's backed-disk path implements the same two latches and a
// completion interrupt.  Keep even a zero Sector Count verbatim: the command
// defines register consumption, while geometry validity is a later CHS concern.
static void cmd_init_params(AtaDevice *d)
{
	d->init_params_cmds++;
	d->active_heads = (uint8_t)((d->device & 0x0fu) + 1u);
	d->active_sectors_per_track = d->seccount;
	d->cur_cmd = 0;
	d->data_len = d->data_idx = 0;
	d->status = ATA_SR_DRDY | ATA_SR_DSC;
	signal_irq(d);
}

// ATA SET FEATURES (0xEF), bounded to the exact feature classes exercised by
// the same-ROM, same-driver QEMU Core99 disk path.  QEMU completes transfer-mode
// selection, read-lookahead enable, and write-cache enable with Status=0x50;
// it honestly rejects the intervening 0x88/0x99 probes with ABRT.
// Our IDENTIFY block advertises no optional PIO/MWDMA mode, so the driver selects
// 0x08 (default PIO) here; accepting unadvertised modes would overstate the model.
static void cmd_set_features(AtaDevice *d)
{
	d->set_features_cmds++;
	bool supported = true;

	switch (d->features) {
	case ATA_FEAT_ENABLE_MEDIA_STATUS:
		if (removable_slave_selected(d)) {
			const bool previously_enabled = d->slave_media_status_enabled;
			// ATA/ATAPI-5 8.37.16 defines version 0 and returns power-eject,
			// lock, and prior-enable capability bits in Cylinder High. Enabling
			// MSN also clears a legacy MEDIA LOCK; retaining it would combine
			// two protocols the standard makes mutually exclusive.
			d->lba_mid = 0x00;
			d->lba_high = (uint8_t)(0x06 | (previously_enabled ? 0x01 : 0));
			d->slave_media_locked = 0;
			d->slave_media_status_enabled = 1;
		} else supported = false;
		break;
	case ATA_FEAT_DISABLE_MEDIA_STATUS:
		if (removable_slave_selected(d)) {
			// Disabling MSN leaves the medium unlocked and restores the legacy
			// Removable Media feature set rather than overlapping the two.
			d->slave_media_status_enabled = 0;
			d->slave_media_locked = 0;
		} else supported = false;
		break;
	case ATA_FEAT_SET_TRANSFER_MODE:
		if (d->disk_dma && !removable_slave_selected(d)) {
			const unsigned dev = selected_index(d);
			if (d->seccount >= 0x20u && d->seccount <= 0x22u) {
				d->transfer_mode = d->seccount;
				d->disk_mwdma_selected[dev] = (uint8_t)((d->seccount - 0x20u) + 1u);
			} else if (d->seccount == 0x00u || d->seccount == 0x01u ||
			           (d->seccount >= 0x08u && d->seccount <= 0x0Cu)) {
				d->transfer_mode = d->seccount;
				d->disk_mwdma_selected[dev] = 0;
			} else {
				supported = false;
			}
		} else if (d->seccount == 0x08) {
			d->transfer_mode = d->seccount;
		} else {
			supported = false;
		}
		break;
	case ATA_FEAT_ENABLE_READ_LOOKAHEAD:
		d->read_lookahead_enabled = 1;
		break;
	case ATA_FEAT_ENABLE_WRITE_CACHE:
		d->write_cache_enabled = 1;
		break;
	default:
		supported = false;
		break;
	}

	d->cur_cmd = 0;
	d->data_len = d->data_idx = 0;
	if (supported) {
		d->set_features_ok++;
		d->status = ATA_SR_DRDY | ATA_SR_DSC;
	} else {
		d->bad_cmds++;
		// ATA/ATAPI-5 1321D rev.3 §8.37.6 marks DSC "not applicable" on a
		// SET FEATURES error, so retain its prior state instead of inventing a
		// command result for that bit.  Clearing it strands the v02.13 KeyLargo
		// AIM, whose next-command guard requires the already-ready device's DSC.
		d->status = ATA_SR_DRDY | ATA_SR_ERR | (d->status & ATA_SR_DSC);
		d->error = ATA_ER_ABRT;
		ata_unsupported_receipt(d, ATA_CMD_SET_FEATURES, false);
		latch_warn(d, "ata: unsupported SET FEATURES subcommand - aborted");
	}
	signal_irq(d);
}

static void cmd_get_media_status(AtaDevice *d)
{
	d->removable_status_cmds++;
	d->cur_cmd = 0;
	d->data_len = d->data_idx = 0;
	d->error = 0;
	if (d->slave_media_status_enabled) {
		if (!d->slave_media_present) d->error |= ATA_ER_NM;
		if (d->slave_media_changed) d->error |= ATA_ER_MC;
		if (d->slave_media_present && d->slave_backend.read_only) d->error |= ATA_ER_WP;
	}
	// MC is a one-shot report; NM and WP are recomputed every query. There is
	// deliberately no MCR producer until the product has a physical-eject action.
	d->slave_media_changed = 0;
	d->status = ATA_SR_DRDY | ATA_SR_DSC | (d->error ? ATA_SR_ERR : 0);
	signal_irq(d);
}

static void cmd_media_eject(AtaDevice *d)
{
	d->removable_eject_cmds++;
	d->cur_cmd = 0;
	d->data_len = d->data_idx = 0;
	if (!d->slave_media_present) {
		// A repeated eject is not a second success. ATA/ATAPI-5 8.17 requires
		// NM so telemetry and product acceptance cannot count an empty drive.
		d->error = ATA_ER_NM;
		d->status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_ERR;
		signal_irq(d);
		return;
	}
	// MEDIA EJECT itself unlocks the medium before removal. Rejecting a locked
	// eject strands guests that follow the command's specified atomic sequence.
	flush_pending_write_batch(d);
	cancel_disk_dma(d);
	d->slave_media_locked = 0;
	d->slave_backend = {};
	d->slave_media_present = 0;
	d->removable_eject_ok++;
	d->status = ATA_SR_DRDY | ATA_SR_DSC;
	signal_irq(d);
}

static void cmd_media_lock(AtaDevice *d, bool locked)
{
	if (locked) d->removable_lock_cmds++;
	else d->removable_unlock_cmds++;
	d->cur_cmd = 0;
	d->data_len = d->data_idx = 0;
	d->error = 0;
	if (!d->slave_media_status_enabled && !d->slave_media_present) {
		d->error = ATA_ER_NM;
		d->status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_ERR;
		signal_irq(d);
		return;
	}
	// Under MSN these legacy commands are specified successful no-ops. This
	// prevents a guest from silently reintroducing a lock MSN just cleared.
	if (!d->slave_media_status_enabled)
		d->slave_media_locked = locked ? 1 : 0;
	d->status = ATA_SR_DRDY | ATA_SR_DSC;
	signal_irq(d);
}

// Flush one fully-buffered WRITE sector to the backend, advance/close the FIFO.
static void flush_write_sector(AtaDevice *d)
{
	if (d->batch_is_write && d->batch_count > 0) {
		const AtaBackend *be = d->batch_dev ? &d->slave_backend : &d->backend;
		uint8_t *bbuf = file_backend_batch_buf(be);
		memcpy(bbuf + (size_t)d->batch_sector_idx * ATA_SECTOR_SIZE, d->buf, ATA_SECTOR_SIZE);
		d->batch_sector_idx++;
		if (d->sectors_left > 0) {
			d->sectors_written++;
			if ((d->device & ATA_DEV_DRV) && d->slave_present)
				d->present_slave_sectors_written++;
			d->cur_lba++;
			d->sectors_left--;
			d->data_idx = 0;
			d->data_len = ATA_SECTOR_SIZE;   // keep DRQ for the next sector
			signal_irq(d);
			return;
		}
		const uint32_t nsec = d->batch_sector_idx;
		const uint64_t start_lba = d->batch_start_lba;
		d->batch_count = 0;
		d->batch_sector_idx = 0;
		d->batch_is_write = 0;
		d->batch_dev = 0;
		if (file_write_sectors(be->opaque, start_lba, nsec, bbuf) == 0) {
			d->batch_write_syscalls++;
			d->sectors_written++;
			if ((d->device & ATA_DEV_DRV) && d->slave_present)
				d->present_slave_sectors_written++;
			d->cur_lba++;
			d->data_len = d->data_idx = 0;
			d->cur_cmd = 0;
			d->status = (uint8_t)((d->status & ~(ATA_SR_DRQ | ATA_SR_BSY)) | ATA_SR_DRDY);
			signal_irq(d);
			return;
		}
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->backend_errors++;
		s_ata_err.write_errors++;
		StorageErrReceipt(&s_ata_printed_write, &s_ata_err.suppressed, "[ATA-ERR]",
		                  "write-error",
		                  "[ATA-ERR] write-error lba=%llu dev=%u sec_wr=%llu (count=%llu)",
		                  (unsigned long long)d->cur_lba, (unsigned)((d->device & ATA_DEV_DRV) ? 1 : 0),
		                  (unsigned long long)d->sectors_written,
		                  (unsigned long long)s_ata_err.write_errors);
		latch_warn(d, "ata: backend write_sector failed / past end");
		signal_irq(d);
		return;
	}
	const AtaBackend *be = active_backend(d);
	if (be->write_sector &&
	    d->cur_lba < be->total_sectors &&
	    be->write_sector(be->opaque, d->cur_lba, d->buf) == 0) {
		d->sectors_written++;
		if ((d->device & ATA_DEV_DRV) && d->slave_present)
			d->present_slave_sectors_written++;
	} else {
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->backend_errors++;
		s_ata_err.write_errors++;
		StorageErrReceipt(&s_ata_printed_write, &s_ata_err.suppressed, "[ATA-ERR]",
		                  "write-error",
		                  "[ATA-ERR] write-error lba=%llu dev=%u sec_wr=%llu (count=%llu)",
		                  (unsigned long long)d->cur_lba, (unsigned)((d->device & ATA_DEV_DRV) ? 1 : 0),
		                  (unsigned long long)d->sectors_written,
		                  (unsigned long long)s_ata_err.write_errors);
		latch_warn(d, "ata: backend write_sector failed / past end");
		signal_irq(d);
		return;
	}
	d->cur_lba++;
	if (d->sectors_left > 0) {
		d->sectors_left--;
		d->data_idx = 0;
		d->data_len = ATA_SECTOR_SIZE;   // keep DRQ for the next sector
	} else {
		d->data_len = d->data_idx = 0;
		d->cur_cmd = 0;
		d->status = (uint8_t)((d->status & ~(ATA_SR_DRQ | ATA_SR_BSY)) | ATA_SR_DRDY);
	}
	/* PIO data-out completion (or readiness for the next sector) raises INTRQ. */
	signal_irq(d);
}

/* #2524 ATA power management (default on; NS_M18_ATA_POWER_CMDS=0 restores the
 * refusals of the power commands; packet DEVICE RESET is not covered, #2661).
 *
 * WHY (contract): ATA/ATAPI-6 (T13/1410D r3a) §6.11 says a device SHALL
 * implement power management. A register-delivered device (our disk) implements
 * at least CHECK POWER MODE, IDLE, IDLE IMMEDIATE, SLEEP, STANDBY and STANDBY
 * IMMEDIATE; a PACKET device that implements the feature set implements CHECK
 * POWER MODE, IDLE IMMEDIATE, SLEEP and STANDBY IMMEDIATE (not IDLE/STANDBY,
 * which carry the Standby timer). §8.6.5: CHECK POWER MODE returns Sector Count
 * 00h Standby, 80h Idle, FFh Active or Idle, and does not change the mode.
 * §6.11.1: SLEEP makes the interface inactive; only a hardware or software
 * reset or DEVICE RESET leaves Sleep. Idle/Standby return to Active on a media
 * access (§6.11 state diagram).
 *
 * WHY (failure it prevents): the 9.2.2 boot sends STANDBY IMMEDIATE to the disk
 * (13 per golden boot) and CHECK POWER MODE to the ATAPI CD (3 per golden); a
 * real drive accepts both, ours aborted them, and every boot printed them as
 * [ATA-ERR] unsupported-after-io. That noise hid the refusals that matter, and
 * an aborted CHECK POWER MODE leaves the driver's view of the drive's power
 * state to whatever its error path assumes.
 *
 * ORACLE: QEMU hw/ide/core.c ide_cmd_table maps E0-E3/E6 and 0x94-0x97/0x99
 * to cmd_nop and E5/0x98 to cmd_check_power_mode (`s->nsector = 0xff`), all
 * HD_CFA_OK, so QEMU ABORTS every power command on a CD and never tracks a
 * mode or sleeps. Here we follow the spec instead, deliberately: the packet
 * device accepts its §6.11 minimum set, and the mode is tracked so CHECK POWER
 * MODE reports what the guest last set.
 *
 * DELIBERATE LIMITS, keep them:
 *  - No Standby timer: IDLE/STANDBY accept and ignore their Sector Count timer,
 *    so the device never spins down on its own (a real drive whose timer never
 *    expires looks the same).
 *  - IDENTIFY (word 82 bit 3) and IDENTIFY PACKET are unchanged; this does not
 *    start advertising the feature set, so guests that gate on that bit still
 *    will not send these commands.
 *  - DEVICE RESET (0x08) on the packet device is NOT gated by this switch
 *    (#2661, packet_device_reset below): it is accepted with =0 too. It is a
 *    mandatory packet command (§8.10), not a power command, and the 9.2.2 wake
 *    path sends it even when the CD never accepted SLEEP; refusing it under =0
 *    brought back the #2658 wake hang. =0 refuses only the commands above.
 *  - Completion status is DRDY|DSC (QEMU sets DSC only for CHECK POWER MODE):
 *    the KeyLargo AIM's next-command guard needs DSC (see cmd_set_features).
 *  - A media command = READ/WRITE SECTORS on the disk, PACKET on the CD. Other
 *    commands (IDENTIFY, SET FEATURES) do not wake an Idle/Standby device. */
static bool is_power_command(uint8_t cmd, bool packet_dev, uint8_t *next, bool *check)
{
	*check = false;
	switch (cmd) {
	case ATA_CMD_STANDBY_IMMEDIATE: *next = ATA_PM_STANDBY; return true;
	case ATA_CMD_IDLE_IMMEDIATE:    *next = ATA_PM_IDLE;    return true;
	case ATA_CMD_SLEEP:             *next = ATA_PM_SLEEP;   return true;
	case ATA_CMD_CHECK_POWER_MODE:  *check = true;          return true;
	default: break;
	}
	if (packet_dev)
		return false;   // §6.11: IDLE/STANDBY and the aliases are not in the packet minimum
	switch (cmd) {
	case ATA_CMD_STANDBY:
	case ATA_CMD_STANDBY_OLD:
	case ATA_CMD_STANDBY_IMMEDIATE_OLD: *next = ATA_PM_STANDBY; return true;
	case ATA_CMD_IDLE:
	case ATA_CMD_IDLE_OLD:
	case ATA_CMD_IDLE_IMMEDIATE_OLD:    *next = ATA_PM_IDLE;    return true;
	case ATA_CMD_SLEEP_OLD:             *next = ATA_PM_SLEEP;   return true;
	case ATA_CMD_CHECK_POWER_MODE_OLD:  *check = true;          return true;
	default: return false;
	}
}

// #2658: DEVICE RESET on the packet device.
//
// WHY (contract): ATA/ATAPI-6 §6.11.1 names DEVICE RESET as one of the ways a
// packet device leaves Sleep, and §8.10 makes the command mandatory for packet
// devices. The ORACLE, QEMU hw/ide/core.c cmd_device_reset (CD_OK), halts any
// transfer, resets the device, restores the signature and returns false, so
// ide_exec_cmd raises NO INTRQ for it.
//
// WHY (failure it prevents): with power commands on (#2524) Mac OS 9.2.2 puts
// the empty CD to SLEEP when the Mac sleeps (Special > Sleep, or Energy Saver
// after ~30 min idle). On wake its driver sends DEVICE RESET to the CD. We used
// to abort that ("abort-while-asleep") and raise INTRQ, nothing in the guest
// acknowledged the interrupt, and the line stayed asserted: the guest re-entered
// the interrupt path forever, Ticks froze and the host CPU sat at 100% (#2658,
// reproduced with Special > Sleep then one key).
//
// DELIBERATE LIMITS, keep them:
//  - Packet device only. A register-delivered disk does not implement DEVICE
//    RESET (§8.10) and keeps aborting it; a slept disk still needs SRST.
//  - NOT gated by power_cmds (#2661). #2659 first gated it with SLEEP, so
//    NS_M18_ATA_POWER_CMDS=0 restored the refusal plus the stuck INTRQ and the
//    guest hung on wake exactly as in #2658 (the wake path resets the CD even
//    though =0 had refused its SLEEP). The command is mandatory for packet
//    devices (§8.10) and QEMU accepts it with no power-management model at
//    all, so accepting it is correct regardless of the switch; =0 now rolls
//    back only the power command set (SLEEP/STANDBY/IDLE/CHECK POWER MODE).
//    Do not move it back behind the switch.
//  - Status is DRDY|DSC, not QEMU's 0x00, matching this model's SRST path:
//    the KeyLargo AIM's next-command guard needs DSC (see power_command).
//  - No INTRQ, and any pending interrupt of this device is dropped (the reset
//    discards the command that raised it). The other device's is untouched.
// What it does NOT establish: that the guest's whole wake path is correct after
// the reset (display/driver re-init); only that this command no longer wedges it.
static void packet_device_reset(AtaDevice *d, unsigned dev)
{
	const bool was_asleep = d->pm_state[dev] == ATA_PM_SLEEP;
	d->pm_state[dev] = ATA_PM_ACTIVE;
	d->pm_device_resets++;
	flush_pending_write_batch(d);
	cancel_disk_dma(d);
	d->cur_cmd = 0; d->is_write_xfer = 0;
	d->data_idx = d->data_len = 0;
	d->atapi_packet_phase = 0;
	d->atapi_media_irq_deferred = 0;
	d->error = 0;
	d->status = ATA_SR_DRDY | ATA_SR_DSC;
	d->seccount = d->lba_low = 1;          // packet signature (QEMU ide_set_signature)
	d->lba_mid = 0x14;
	d->lba_high = 0xeb;
	if (d->per_device_irq)
		d->dev_irq_pending[dev] = 0;
	else
		d->irq_pending = 0;
	recompute_irq(d);
	static bool printed = false;
	if (!printed) {
		printed = true;
		fprintf(stderr, "[ATA-PM] DEVICE RESET accepted on packet device dev=%u woke=%d "
		        "cmd_seq=%llu (no INTRQ, per QEMU cmd_device_reset; #2658; printed once, "
		        "count in pm_device_resets)\n",
		        dev, was_asleep ? 1 : 0, (unsigned long long)d->command_seq);
	}
}

// Returns true when `cmd` was consumed (completed or aborted for Sleep).
static bool power_command(AtaDevice *d, uint8_t cmd, bool packet_dev)
{
	const unsigned dev = selected_index(d);
	if (packet_dev && cmd == ATA_CMD_DEVICE_RESET) {
		// Before the power_cmds gate (#2661: the reset is mandatory and the wake
		// path sends it with =0 too) and before the Sleep check (DEVICE RESET is
		// how a slept CD wakes, #2658).
		packet_device_reset(d, dev);
		return true;
	}
	if (!d->power_cmds)
		return false;
	if (d->pm_state[dev] == ATA_PM_SLEEP) {
		// §6.11.1: a slept interface does not execute commands until reset. Abort
		// (with INTRQ, so a driver that ignores the contract fails fast instead of
		// waiting forever) and leave the device asleep.
		d->pm_sleep_aborts++;
		d->aborts++;
		s_ata_err.sleep_aborts++;
		d->cur_cmd = 0;
		d->data_len = d->data_idx = 0;
		d->error = ATA_ER_ABRT;
		d->status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_ERR;
		StorageErrReceipt(&s_ata_printed_sleep, &s_ata_err.suppressed, "[ATA-ERR]",
		                  "abort-while-asleep",
		                  "[ATA-ERR] abort-while-asleep cmd=0x%02x dev=%u packet_dev=%u "
		                  "cmd_seq=%llu (count=%llu)",
		                  (unsigned)cmd, dev, (unsigned)packet_dev,
		                  (unsigned long long)d->command_seq,
		                  (unsigned long long)s_ata_err.sleep_aborts);
		signal_irq(d);
		return true;
	}
	uint8_t next = ATA_PM_ACTIVE;
	bool check = false;
	if (!is_power_command(cmd, packet_dev, &next, &check)) {
		// §6.11 state diagram: a media access returns Idle/Standby to Active.
		const bool disk_dma_media = d->disk_dma &&
		    (cmd == ATA_CMD_READ_DMA || cmd == ATA_CMD_READ_DMA_NORET ||
		     cmd == ATA_CMD_WRITE_DMA || cmd == ATA_CMD_WRITE_DMA_NORET);
		const bool media = packet_dev ? cmd == ATA_CMD_PACKET
		                              : (cmd == ATA_CMD_READ_SECTORS ||
		                                 cmd == ATA_CMD_WRITE_SECTORS ||
		                                 disk_dma_media);
		if (media && d->pm_state[dev] != ATA_PM_ACTIVE) {
			d->pm_state[dev] = ATA_PM_ACTIVE;
			d->pm_wakes++;
		}
		return false;
	}
	d->pm_cmds++;
	d->cur_cmd = 0;
	d->data_len = d->data_idx = 0;
	d->error = 0;
	if (check)
		d->seccount = d->pm_state[dev] == ATA_PM_STANDBY ? 0x00
		            : d->pm_state[dev] == ATA_PM_IDLE    ? 0x80 : 0xFF;
	else
		d->pm_state[dev] = next;
	d->status = ATA_SR_DRDY | ATA_SR_DSC;
	signal_irq(d);   // non-data command completion raises INTRQ (QEMU ide_exec_cmd too)
	return true;
}

// SET FEATURES 0x03 on the packet device (#2524). ATA/ATAPI-6 §8.37 makes SET
// FEATURES mandatory for every device; Sector Count 00000_000/00000_001 = PIO
// default, 00001_nnn = PIO flow-control mode n. QEMU cmd_set_features (ALL_OK,
// so CD too) accepts any PIO value and any DMA value. We accept PIO and keep
// aborting DMA: IDENTIFY PACKET advertises no DMA (words 49/62/63/88 are 0), and
// a guest that believed DMA was set would then wait for a transfer we never do.
// Transfer timing is not modelled, so accepting changes nothing but the status.
static bool packet_set_features(AtaDevice *d)
{
	if (d->features != ATA_FEAT_SET_TRANSFER_MODE)
		return false;
	const unsigned family = d->seccount >> 3, mode = d->seccount & 7u;
	if (family == 4 && mode <= 2 && d->atapi.dma_capable &&
	    d->atapi.peripheral_type == ATAPI_PERIPHERAL_CDROM) {
		// #2524 (NS_M18_ATAPI_DMA=1): Multiword DMA 0-2 is advertised, so it is
		// accepted (QEMU cmd_set_features case 0x04 records 1 << (val + 8) in
		// word 63). Single-word and Ultra DMA stay refused: not advertised.
		d->atapi.mwdma_selected = (uint8_t)(mode + 1);
	} else if (!d->power_cmds || family > 1) {
		return false;   // single-word / Ultra DMA, or MWDMA without the flag
	} else {
		d->atapi.mwdma_selected = 0;   // a PIO mode deselects DMA (QEMU: word 63 = 7)
	}
	d->set_features_cmds++;
	d->set_features_ok++;
	d->pkt_xfer_mode_ok++;
	d->cur_cmd = 0;
	d->data_len = d->data_idx = 0;
	d->error = 0;
	d->status = ATA_SR_DRDY | ATA_SR_DSC;
	signal_irq(d);
	return true;
}

// Command dispatch (Command register write at +0x70).
static void exec_command(AtaDevice *d, uint8_t cmd)
{
	if (s_pio_obs.enabled) s_pio_obs.invalidate();
	if (d->cur_cmd) ata_abandon_receipt(d, cmd);   // observation only; state untouched
	flush_pending_write_batch(d);
	cancel_disk_dma(d);
	d->last_cmd = cmd;                              // observation only (#2604 receipt)
	d->error = 0;
	const bool present_slave =
		(d->device & ATA_DEV_DRV) && d->slave_present && !atapi_selected(d);
	if (present_slave) {
		d->present_slave_commands++;
		switch (cmd) {
		case ATA_CMD_IDENTIFY:      d->present_slave_identify_cmds++; break;
		case ATA_CMD_INIT_PARAMS:   d->present_slave_init_params_cmds++; break;
		case ATA_CMD_READ_SECTORS:  d->present_slave_read_cmds++; break;
		case ATA_CMD_WRITE_SECTORS: d->present_slave_write_cmds++; break;
		case ATA_CMD_READ_DMA:
		case ATA_CMD_READ_DMA_NORET:
			if (d->disk_dma) d->present_slave_read_cmds++;
			break;
		case ATA_CMD_WRITE_DMA:
		case ATA_CMD_WRITE_DMA_NORET:
			if (d->disk_dma) d->present_slave_write_cmds++;
			break;
		default: break;
		}
	}
	const uint64_t seq = ++d->command_seq;
	if (cmd == ATA_CMD_IDENTIFY && d->first_identify_seq == 0)
		d->first_identify_seq = seq;
	else if (cmd == ATA_CMD_INIT_PARAMS && d->first_init_params_seq == 0)
		d->first_init_params_seq = seq;
	else if ((cmd == ATA_CMD_READ_SECTORS ||
	          (d->disk_dma && (cmd == ATA_CMD_READ_DMA || cmd == ATA_CMD_READ_DMA_NORET))) &&
	         d->first_read_seq == 0)
		d->first_read_seq = seq;
	if (power_command(d, cmd, atapi_selected(d)))
		return;
	if (atapi_selected(d)) {
		switch (cmd) {
		case ATA_CMD_IDENTIFY_PACKET:
			d->identify_packet_cmds++;
			AtapiBuildIdentifyPacketForDevice(&d->atapi, d->buf);
			d->data_idx = 0; d->data_len = ATA_SECTOR_SIZE;
			d->cur_cmd = cmd; d->is_write_xfer = 0;
			d->status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ;
			signal_irq(d);
			return;
		case ATA_CMD_PACKET:
			d->packet_cmds++;
			// #2524: Features bit 0 = DMA (ATA/ATAPI-6 8.21; QEMU cmd_packet
			// atapi_dma = feature & 1). Without NS_M18_ATAPI_DMA the bit is
			// ignored as before, so a default-off guest is unchanged.
			d->atapi_pkt_dma = (d->atapi.dma_capable && (d->features & 1)) ? 1 : 0;
			d->data_idx = 0; d->data_len = sizeof(d->atapi_cdb);
			d->cur_cmd = cmd; d->atapi_packet_phase = 1; d->is_write_xfer = 1;
			d->seccount = ATAPI_IR_CD;
			d->status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_DRQ;
			// CDB readiness is synchronous with PACKET, matching dev_atapi's
			// non-overlapped PIO contract.  Completion/data phases interrupt.
			return;
		case ATA_CMD_SET_FEATURES:
			if (packet_set_features(d))
				return;
			// fall through: other subcommands and DMA modes still abort
		default:
			d->bad_cmds++; d->aborts++; d->cur_cmd = 0;
			d->status = ATA_SR_DRDY | ATA_SR_DSC | ATA_SR_ERR; d->error = ATA_ER_ABRT;
			ata_unsupported_receipt(d, cmd, true);
			latch_warn(d, "ata: unsupported command for ATAPI device");
			signal_irq(d);
			return;
		}
	}
	// ATA-1..ATA-4 RECALIBRATE (0x10..0x1F; low nibble is legacy step rate):
	// Mac OS 9 Apple System Profiler issues 0x10 during ATA probing; QEMU
	// hw/ide/core.c maps 0x10..0x1F to cmd_nop on HD (aborted on ATAPI).
	// Accepting on register-delivered disk avoids aborts and raises INTRQ.
	if ((cmd & 0xF0u) == ATA_CMD_RECALIBRATE) {
		d->cur_cmd = 0;
		d->is_write_xfer = 0;
		d->data_len = d->data_idx = 0;
		d->error = 0;
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ | ATA_SR_ERR)) |
		                      ATA_SR_DRDY | ATA_SR_DSC);
		signal_irq(d);
		return;
	}
	switch (cmd) {
	case ATA_CMD_IDENTIFY:
		d->identify_cmds++;
		build_identify(d);
		d->cur_cmd = ATA_CMD_IDENTIFY;
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_ERR)) |
		                      ATA_SR_DRQ | ATA_SR_DRDY);
		signal_irq(d);
		break;
	case ATA_CMD_READ_SECTORS:
		cmd_read_sectors(d);
		break;
	case ATA_CMD_WRITE_SECTORS:
		cmd_write_sectors(d);
		break;
	case ATA_CMD_READ_DMA:
	case ATA_CMD_READ_DMA_NORET:
		if (d->disk_dma && !removable_slave_selected(d)) cmd_read_dma(d, cmd);
		else goto unsupported_ata_command;
		break;
	case ATA_CMD_WRITE_DMA:
	case ATA_CMD_WRITE_DMA_NORET:
		if (d->disk_dma && !removable_slave_selected(d)) cmd_write_dma(d, cmd);
		else goto unsupported_ata_command;
		break;
	case ATA_CMD_INIT_PARAMS:
		cmd_init_params(d);
		break;
	case ATA_CMD_SET_FEATURES:
		cmd_set_features(d);
		break;
	case ATA_CMD_GET_MEDIA_STATUS:
		if (removable_slave_selected(d)) cmd_get_media_status(d);
		else goto unsupported_ata_command;
		break;
	case ATA_CMD_MEDIA_EJECT:
		if (removable_slave_selected(d)) cmd_media_eject(d);
		else goto unsupported_ata_command;
		break;
	case ATA_CMD_MEDIA_LOCK:
	case ATA_CMD_MEDIA_UNLOCK:
		if (removable_slave_selected(d)) cmd_media_lock(d, cmd == ATA_CMD_MEDIA_LOCK);
		else goto unsupported_ata_command;
		break;
	case ATA_CMD_FLUSH_CACHE:
	case ATA_CMD_FLUSH_CACHE_EXT: {
		const AtaBackend *be = active_backend(d);
		if (selected_medium_absent(d) || !be ||
		    (!be->read_sector && !be->opaque && !be->flush)) {
			d->aborts++;
			d->cur_cmd = 0;
			d->is_write_xfer = 0;
			d->data_len = d->data_idx = 0;
			d->error = ATA_ER_ABRT;
			d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
			                      ATA_SR_ERR | ATA_SR_DRDY);
			signal_irq(d);
			break;
		}
		bool flush_ok = true;
		if (be->flush)
			flush_ok = (be->flush(be->opaque) == 0);
		else if (be->read_sector == file_read_sector)
			flush_ok = AtaBackendFlushFile(be);
		if (flush_ok) {
			d->flush_cmds++;
			d->cur_cmd = 0;
			d->is_write_xfer = 0;
			d->data_len = d->data_idx = 0;
			d->error = 0;
			d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ | ATA_SR_ERR)) |
			                      ATA_SR_DRDY | ATA_SR_DSC);
			signal_irq(d);
		} else {
			d->aborts++;
			d->backend_errors++;
			d->cur_cmd = 0;
			d->is_write_xfer = 0;
			d->data_len = d->data_idx = 0;
			d->error = ATA_ER_ABRT;
			d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
			                      ATA_SR_ERR | ATA_SR_DRDY);
			latch_warn(d, "ata: FLUSH CACHE host flush failed - aborted");
			signal_irq(d);
		}
		break;
	}
	default:
	unsupported_ata_command:
		d->bad_cmds++;
		d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
		                      ATA_SR_ERR | ATA_SR_DRDY);
		d->error = ATA_ER_ABRT;
		d->cur_cmd = 0;
		ata_unsupported_receipt(d, cmd, false);
		latch_warn(d, "ata: unsupported command - aborted");
		signal_irq(d);
		break;
	}
}

// The current machine has one populated target: device 0.  The QEMU Core99
// differential shows that selecting absent device 1 preserves taskfile register
// readback for the 0x55/0xAA probe, but Status and AltStatus read 0x00 and command
// writes do not execute.  Keep this selection predicate local so adding a real
// second backend later has one explicit seam.
static bool absent_slave_selected(const AtaDevice *d)
{
	return (d->device & ATA_DEV_DRV) != 0 && !d->slave_present && !atapi_selected(d);
}

// ---------------------------------------------------------------------------
// Data-port FIFO reads (READ SECTORS / IDENTIFY) and writes (WRITE SECTORS).

int AtaAtapiDmaActive(const AtaDevice *d)
{
	return d && atapi_selected(d) && d->cur_cmd == ATA_CMD_PACKET &&
	       !d->atapi_packet_phase && d->atapi.dma_mode && AtapiDataReady(&d->atapi);
}

int AtaAtapiDmaRead(AtaDevice *d, uint8_t *dst, uint32_t len, uint32_t *moved)
{
	*moved = 0;
	if (!AtaAtapiDmaActive(d)) {
		d->atapi_dma_not_ready++;
		return ATA_DMA_NOT_READY;
	}
	if (d->atapi.data_out_active)
		return ATA_DMA_REFUSED;   // packet data-out stays PIO (not advertised)
	if (!AtapiDmaTransferReady(&d->atapi)) {
		d->atapi.pacing_stalls++;
		d->atapi_dma_not_ready++;
		return ATA_DMA_NOT_READY;
	}
	if (s_pio_obs.enabled) s_pio_obs.invalidate();
	*moved = AtapiDmaRead(&d->atapi, dst, len);
	sync_atapi_taskfile(d);
	fold_atapi_irq(d);            // status phase reached: the completion INTRQ
	if (!AtapiDataReady(&d->atapi))
		d->cur_cmd = 0;
	signal_deferred_atapi_media_if_idle(d);
	return ATA_DMA_OK;
}

int AtaDiskDmaActive(const AtaDevice *d)
{
	return (d && d->disk_dma && d->dma_active != 0 &&
	        !atapi_selected(d) && selected_index(d) == d->dma_dev &&
	        d->dma_stage_buf != NULL && d->dma_offset < d->dma_total_bytes)
		? (int)d->dma_active : 0;
}

int AtaDiskDmaRead(AtaDevice *d, uint8_t *dst, uint32_t len, uint32_t *moved)
{
	if (moved) *moved = 0;
	if (!d || !d->disk_dma || d->dma_active == 0 ||
	    atapi_selected(d) || selected_index(d) != d->dma_dev ||
	    !d->dma_stage_buf || d->dma_offset >= d->dma_total_bytes) {
		if (d) d->disk_dma_not_ready++;
		return ATA_DMA_NOT_READY;
	}
	if (d->dma_active != 1)
		return ATA_DMA_REFUSED;   // WRITE DMA active: cannot serve INPUT
	if (s_pio_obs.enabled) s_pio_obs.invalidate();
	const uint32_t avail = d->dma_total_bytes - d->dma_offset;
	const uint32_t n = (len < avail) ? len : avail;
	if (n && dst)
		memcpy(dst, d->dma_stage_buf + d->dma_offset, n);
	d->dma_offset += n;
	if (moved) *moved = n;
	if (d->dma_offset == d->dma_total_bytes) {
		const uint32_t sectors = d->dma_total_bytes / ATA_SECTOR_SIZE;
		d->sectors_read += sectors;
		d->dma_sectors_read += sectors;
		if (d->dma_dev && d->slave_present)
			d->present_slave_sectors_read += sectors;
		cancel_disk_dma(d);
		d->cur_cmd = 0;
		d->sectors_left = 0;
		d->status = ATA_SR_DRDY | ATA_SR_DSC;
		signal_irq(d);
		signal_deferred_atapi_media_if_idle(d);
	}
	return ATA_DMA_OK;
}

int AtaDiskDmaWrite(AtaDevice *d, const uint8_t *src, uint32_t len, uint32_t *moved)
{
	if (moved) *moved = 0;
	if (!d || !d->disk_dma || d->dma_active == 0 ||
	    atapi_selected(d) || selected_index(d) != d->dma_dev ||
	    !d->dma_stage_buf || d->dma_offset >= d->dma_total_bytes) {
		if (d) d->disk_dma_not_ready++;
		return ATA_DMA_NOT_READY;
	}
	if (d->dma_active != 2)
		return ATA_DMA_REFUSED;   // READ DMA active: cannot serve OUTPUT
	if (s_pio_obs.enabled) s_pio_obs.invalidate();
	const uint32_t avail = d->dma_total_bytes - d->dma_offset;
	const uint32_t n = (len < avail) ? len : avail;
	if (n && src)
		memcpy(d->dma_stage_buf + d->dma_offset, src, n);
	d->dma_offset += n;
	if (moved) *moved = n;
	if (d->dma_offset == d->dma_total_bytes) {
		const uint32_t sectors = d->dma_total_bytes / ATA_SECTOR_SIZE;
		const uint64_t start_lba = d->dma_start_lba;
		const uint8_t dev = d->dma_dev;
		uint8_t *stage = d->dma_stage_buf;
		const AtaBackend *be = dev ? &d->slave_backend : &d->backend;
		bool write_ok = false;
		if (be->write_sector && !be->read_only &&
		    start_lba < be->total_sectors && sectors <= be->total_sectors - start_lba) {
			if (be->write_sector == file_write_sector && be->opaque) {
				if (file_write_sectors(be->opaque, start_lba, sectors, stage) == 0) {
					d->batch_write_syscalls++;
					write_ok = true;
				}
			} else {
				write_ok = true;
				for (uint32_t i = 0; i < sectors; i++) {
					if (be->write_sector(be->opaque, start_lba + i,
					                     stage + (size_t)i * ATA_SECTOR_SIZE) != 0) {
						write_ok = false;
						break;
					}
				}
			}
		}
		cancel_disk_dma(d);
		d->cur_cmd = 0;
		d->sectors_left = 0;
		if (write_ok) {
			d->sectors_written += sectors;
			d->dma_sectors_written += sectors;
			if (dev && d->slave_present)
				d->present_slave_sectors_written += sectors;
			d->status = ATA_SR_DRDY | ATA_SR_DSC;
		} else {
			d->status = (uint8_t)((d->status & ~(ATA_SR_BSY | ATA_SR_DRQ)) |
			                      ATA_SR_ERR | ATA_SR_DRDY);
			d->error = ATA_ER_ABRT;
			d->backend_errors++;
			d->disk_dma_aborts++;
			s_ata_err.write_errors++;
			StorageErrReceipt(&s_ata_printed_write, &s_ata_err.suppressed, "[ATA-ERR]",
			                  "write-error",
			                  "[ATA-ERR] write-error lba=%llu dev=%u sec_wr=%llu (count=%llu)",
			                  (unsigned long long)start_lba, (unsigned)dev,
			                  (unsigned long long)d->sectors_written,
			                  (unsigned long long)s_ata_err.write_errors);
			latch_warn(d, "ata: WRITE DMA backend write failed");
		}
		signal_irq(d);
		signal_deferred_atapi_media_if_idle(d);
	}
	return ATA_DMA_OK;
}

static __attribute__((noinline)) uint32_t data_read_cold(AtaDevice *d, unsigned size)
{
	if (__builtin_expect(atapi_selected(d), 0) &&
	    d->cur_cmd == ATA_CMD_PACKET && !d->atapi_packet_phase) {
		if (s_pio_obs.enabled) s_pio_obs.invalidate();
		uint32_t value = 0;
		for (unsigned i = 0; i < size; i += 2)
			value |= (uint32_t)AtapiReadWord(&d->atapi) << (8 * i);
		sync_atapi_taskfile(d);
		fold_atapi_irq(d);
		if (!AtapiDataReady(&d->atapi)) {
			d->cur_cmd = 0;
		}
		if (__builtin_expect(d->atapi_media_irq_deferred != 0, 0))
			signal_deferred_atapi_media_if_idle(d);
		return value;
	}
	// Serve `size` bytes (2 or 4) from the FIFO, little-endian.
	const unsigned observed_index = d->data_idx;
	uint32_t v = 0;
	if (__builtin_expect(d->data_idx + size <= d->data_len && (size == 2 || size == 4), 1)) {
		const uint8_t *src = d->buf + d->data_idx;
		v = (uint32_t)src[0] | ((uint32_t)src[1] << 8);
		if (size == 4)
			v |= ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
		d->data_idx += size;
	} else {
		for (unsigned i = 0; i < size; i++) {
			uint8_t byte = 0;
			if (d->data_idx < d->data_len)
				byte = d->buf[d->data_idx++];
			v |= (uint32_t)byte << (8 * i);
		}
	}
	if (__builtin_expect(s_pio_obs.enabled, 0))
		s_pio_obs.consume((uintptr_t)d, observed_index, size, v);
	// FIFO drained?  Advance the command (next sector or completion).
	if (__builtin_expect(d->data_len && d->data_idx >= d->data_len, 0)) {
		if (d->cur_cmd == ATA_CMD_READ_SECTORS) {
			if (d->sectors_left > 0) {
				d->sectors_left--;
				load_read_sector(d);
				if (d->cur_cmd)
					d->cur_lba++;
			} else {
				d->data_len = d->data_idx = 0;
				d->cur_cmd = 0;
				d->batch_count = 0;
				d->batch_sector_idx = 0;
				d->status = (uint8_t)((d->status & ~(ATA_SR_DRQ | ATA_SR_BSY)) |
				                      ATA_SR_DRDY);
			}
		} else {   // IDENTIFY (single block)
			d->data_len = d->data_idx = 0;
			d->cur_cmd = 0;
			d->status = (uint8_t)((d->status & ~(ATA_SR_DRQ | ATA_SR_BSY)) |
			                      ATA_SR_DRDY);
		}
		if (__builtin_expect(d->atapi_media_irq_deferred != 0, 0))
			signal_deferred_atapi_media_if_idle(d);
	} else if (__builtin_expect(d->atapi_media_irq_deferred != 0, 0)) {
		signal_deferred_atapi_media_if_idle(d);
	}
	return v;
}

static void data_write(AtaDevice *d, unsigned size, uint32_t value)
{
	// #3242: ATA disk WRITE SECTORS PIO dominates install-copy MMIO volume.
	// Check !atapi_selected first, pack 2/4-byte LE words without per-byte
	// bounds loops, and only check deferred ATAPI media IRQ on sector flush
	// (mid-sector cur_cmd is non-zero so the channel is never idle).
	if (__builtin_expect(!atapi_selected(d), 1)) {
		if (__builtin_expect(!(d->is_write_xfer && d->data_len), 0)) {
			latch_warn(d, "ata: Data-port write with no WRITE command in progress");
			return;
		}
		if (__builtin_expect(d->data_idx + size <= d->data_len && (size == 2 || size == 4), 1)) {
			uint8_t *dst = d->buf + d->data_idx;
			dst[0] = (uint8_t)value;
			dst[1] = (uint8_t)(value >> 8);
			if (size == 4) {
				dst[2] = (uint8_t)(value >> 16);
				dst[3] = (uint8_t)(value >> 24);
			}
			d->data_idx += size;
		} else {
			for (unsigned i = 0; i < size; i++) {
				if (d->data_idx < d->data_len)
					d->buf[d->data_idx++] = (uint8_t)((value >> (8 * i)) & 0xFF);
			}
		}
		if (__builtin_expect(d->data_idx >= d->data_len, 0)) {
			flush_write_sector(d);
			if (__builtin_expect(d->atapi_media_irq_deferred != 0, 0))
				signal_deferred_atapi_media_if_idle(d);
		}
		return;
	}
	if (d->cur_cmd == ATA_CMD_PACKET && d->atapi_packet_phase) {
		for (unsigned i = 0; i < size && d->data_idx < sizeof(d->atapi_cdb); i++)
			d->atapi_cdb[d->data_idx++] = (uint8_t)(value >> (8 * i));
		if (d->data_idx == sizeof(d->atapi_cdb)) {
			d->atapi_packet_phase = 0; d->data_idx = d->data_len = 0; d->is_write_xfer = 0;
			d->atapi.byte_count_limit = (uint16_t)d->lba_mid |
			                              ((uint16_t)d->lba_high << 8);
			d->atapi.dma_mode = d->atapi_pkt_dma;
			if (d->atapi_pkt_dma)
				d->atapi.dma_cmds++;
			if (AtapiExecutePacket(&d->atapi, d->atapi_cdb)) {
				d->cur_cmd = 0;
			} else if (!AtapiDataReady(&d->atapi)) {
				d->cur_cmd = 0;
			}
			sync_atapi_taskfile(d);
			if (d->atapi.dma_mode && d->cur_cmd == ATA_CMD_PACKET &&
			    !d->atapi.data_out_active) {
				// #2524: DMA data-in phase. No INTRQ here: the device asserts
				// DMARQ and the DBDMA channel moves the bytes; the status phase
				// raises INTRQ when the last byte leaves (QEMU macio.c
				// pmac_ide_atapi_transfer_cb -> ide_atapi_cmd_ok). Restart a
				// channel the driver already set running (QEMU ide_dbdma_start
				// -> DBDMA_kick), so either RUN/PACKET order works.
				d->atapi.irq_pending = 0;
				if (d->dma_kick)
					d->dma_kick(d->dma_kick_opaque);
				signal_deferred_atapi_media_if_idle(d);
				return;
			}
			// CDB accepted: the packet core has entered its data or status phase.
			// The CD's INTRQ is raised unconditionally (unchanged); per-device
			// mode consumes the core's own flag so it is one memory, not two.
			if (d->per_device_irq)
				d->atapi.irq_pending = 0;
			signal_irq(d);
		}
		signal_deferred_atapi_media_if_idle(d);
		return;
	}
	if (d->cur_cmd == ATA_CMD_PACKET && d->atapi.data_out_active) {
		/* PACKET DATA OUT belongs to AtapiDevice after the CDB phase. The shared
		 * taskfile must keep routing writes there until the packet command reaches
		 * status; falling through to ATA WRITE SECTORS rejects every Zip write even
		 * though the standalone packet core is correct. */
		AtapiWrite(&d->atapi, d->atapi.base + ATAPI_REG_DATA, size, value);
		sync_atapi_taskfile(d);
		fold_atapi_irq(d);
		if (!AtapiDataReady(&d->atapi))
			d->cur_cmd = 0;
		signal_deferred_atapi_media_if_idle(d);
		return;
	}
	latch_warn(d, "ata: Data-port write with no WRITE command in progress");
}

// ---------------------------------------------------------------------------
// MMIODevice trampolines

static __attribute__((noinline)) uint64_t ata_read_taskfile_cold(
	AtaDevice *d, uint32_t off, unsigned size)
{
	if (off == ATA_REG_TIMING) {
		d->timing_reads++;
		if (size != 4)
			latch_warn(d, "ata: non-32-bit access to timing register");
		return d->timing_config;
	}

	if (size != 1) {
		latch_warn(d, "ata: non-8-bit access to a taskfile register");
		// fall through with size treated as a byte read of the low lane
	}

	switch (off) {
	case ATA_REG_ERROR:     return d->error;
	case ATA_REG_SECCOUNT:  return absent_slave_selected(d) ? d->absent_slave_seccount : d->seccount;
	case ATA_REG_LBA_LOW:   return absent_slave_selected(d) ? d->absent_slave_lba_low : d->lba_low;
	case ATA_REG_LBA_MID:   return absent_slave_selected(d) ? d->absent_slave_lba_mid : d->lba_mid;
	case ATA_REG_LBA_HIGH:  return absent_slave_selected(d) ? d->absent_slave_lba_high : d->lba_high;
	case ATA_REG_DEVICE:    return d->device;
	case ATA_REG_STATUS: {
		if (absent_slave_selected(d)) return 0;
		const uint8_t status = d->status;
		if (atapi_selected(d))
			(void)AtapiRead(&d->atapi, d->atapi.base + ATAPI_REG_STATUS, 1);
		if (d->irq_asserted)
			ata_irq_cleared_before_iack_check(d, status);   // observation only
		clear_irq(d);                 // ATA Status read acknowledges INTRQ
		signal_deferred_atapi_media_if_idle(d);
		return status;
	}
	case ATA_REG_ALTSTATUS:
		return absent_slave_selected(d) ? 0 : d->status;
	default:
		latch_warn(d, "ata: read of unknown taskfile offset");
		return 0xFFu;
	}
}

uint64_t AtaRead(void *opaque, uint32_t addr, unsigned size)
{
	AtaDevice *d = (AtaDevice *)opaque;
	const uint32_t off = addr - d->base;
	d->reads++;

	if (__builtin_expect(off == ATA_REG_DATA, 1)) {
		const unsigned eff = (size >= 2) ? size : 2;
		const unsigned idx = d->data_idx;
		// Frameless leaf fast path for steady-state mid-sector 16/32-bit PIO
		// Data-port reads: avoids spilling callee-saved registers when neither
		// sector drain, ATAPI packet mode, nor diagnostics are active.
		if (__builtin_expect(!atapi_selected(d) && (eff == 2 || eff == 4) &&
		                     idx + eff < d->data_len && !s_pio_obs.enabled &&
		                     d->atapi_media_irq_deferred == 0, 1)) {
			const uint8_t *src = d->buf + idx;
			uint32_t v = (uint32_t)src[0] | ((uint32_t)src[1] << 8);
			if (eff == 4)
				v |= ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
			d->data_idx = idx + eff;
			return v;
		}
		return data_read_cold(d, eff);
	}
	return ata_read_taskfile_cold(d, off, size);
}

void AtaWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	AtaDevice *d = (AtaDevice *)opaque;
	uint32_t off = addr - d->base;
	uint32_t v = (uint32_t)value;
	d->writes++;

	if (off == ATA_REG_DATA) {
		data_write(d, (size >= 2) ? size : 2, v);
		return;
	}
	if (off == ATA_REG_TIMING) {
		d->timing_writes++;
		if (size != 4) {
			latch_warn(d, "ata: non-32-bit access to timing register");
			return;
		}
		d->timing_config = v;
		return;
	}

	uint8_t b = (uint8_t)(v & 0xFF);
	switch (off) {
	case ATA_REG_FEATURES:
		if (absent_slave_selected(d)) d->absent_slave_features = b;
		else d->features = b;
		break;
	case ATA_REG_SECCOUNT:
		if (absent_slave_selected(d)) d->absent_slave_seccount = b;
		else { d->seccount = b; atapi_note_presence_probe(d, off, b); }
		break;
	case ATA_REG_LBA_LOW:
		if (absent_slave_selected(d)) d->absent_slave_lba_low = b;
		else { d->lba_low = b; atapi_note_presence_probe(d, off, b); }
		break;
	case ATA_REG_LBA_MID:
		if (absent_slave_selected(d)) d->absent_slave_lba_mid = b;
		else d->lba_mid = b;
		break;
	case ATA_REG_LBA_HIGH:
		if (absent_slave_selected(d)) d->absent_slave_lba_high = b;
		else d->lba_high = b;
		break;
	case ATA_REG_DEVICE:
		if ((d->device ^ b) & ATA_DEV_DRV) {
			if (s_pio_obs.enabled) s_pio_obs.invalidate();
			flush_pending_write_batch(d);
			if (d->dma_active) {
				cancel_disk_dma(d);
				d->cur_cmd = 0;
				d->sectors_left = 0;
				d->status &= (uint8_t)~ATA_SR_DRQ;
			}
		}
		if (!(d->device & ATA_DEV_DRV) && (b & ATA_DEV_DRV))
			d->slave_selects++;
		{
		const unsigned prev_sel = selected_index(d);
		d->device = b;
		// Per-device INTRQ: the line now follows the newly selected device. A
		// pending left on the deselected device is parked (line released), and
		// a parked pending on the reselected device drives INTRQ again: the
		// ATA-4 §9 contract and new guest-visible behaviour versus the legacy
		// latch (watch 0d r > i). Legacy mode: no change on select.
		if (d->per_device_irq && selected_index(d) != prev_sel) {
			const uint8_t was = d->irq_asserted;
			if (d->dev_irq_pending[selected_index(d)]) {   // receipt owner (#2613)
				d->irq_owner = atapi_selected(d) ? ATA_IRQ_OWNER_CD : ATA_IRQ_OWNER_DISK;
				d->irq_owner_dev = (uint8_t)selected_index(d);
			}
			recompute_irq(d);
			if (!was && d->irq_asserted && d->dev_irq_pending[selected_index(d)])
				d->irq_reselect_raises++;
			if (d->dev_irq_pending[prev_sel] && !d->irq_pending)
				d->irq_deselect_parks++;
		}
		}
		if (atapi_selected(d)) {
			d->seccount = d->lba_low = 1;
			d->lba_mid = 0x14;
			d->lba_high = 0xeb;
		} else if ((b & ATA_DEV_DRV) && d->slave_present) {
			// Do not leak the master's ATAPI signature into the installer target.
			// QEMU's ATA disk reset signature is count/number=01/01, cylinder=0.
			d->seccount = d->lba_low = 1;
			d->lba_mid = d->lba_high = 0;
			d->status = ATA_SR_DRDY | ATA_SR_DSC;
		}
		break;
	case ATA_REG_COMMAND:
		if (absent_slave_selected(d))
			d->slave_commands++;
		else
			exec_command(d, b);
		break;
	case ATA_REG_DEVCTRL:
		// Software reset: re-arm the ATA reset signature (keep backend + telemetry).
		if ((b & ATA_DC_SRST) && !(d->devctrl & ATA_DC_SRST)) {
			// #2524 follow-up: live receipt for a guest soft reset that lands
			// after this channel has moved data since the previous SRST. Why:
			// an ATA Manager that times out or exhausts its retries recovers
			// with exactly this reset, and before this line it left no trace
			// at all (no counter, no log). Init-time resets (driver bring-up,
			// before any sector or packet block moves) stay silent, so a boot
			// that never stalls on the bus prints nothing.
			// What it does NOT establish: WHY the guest reset. A reset after
			// I/O is also what a driver re-initialising the bus for its own
			// reasons would do (sleep/wake, a media change policy, a new
			// driver taking over); the line is a timestamped device-side fact
			// to line up against the guest's own error, not a diagnosis. It
			// also does not see a reset the guest performs some other way
			// (DEVICE RESET 0x08 to the packet device, a host-side AtaReset),
			// and it covers only this shared ATA/ATAPI taskfile, not the
			// standalone dev_atapi.cpp device.
			const uint64_t io_now = channel_io_total(d);
			s_ata_err.srst++;
			if (io_now != d->srst_io_mark) {
				s_ata_err.srst_after_io++;
				StorageErrReceipt(&s_ata_printed_srst, &s_ata_err.suppressed, "[ATA-ERR]",
				                  "srst",
				                  "[ATA-ERR] srst after-io io_since_prev=%llu cmd=0x%02x "
				                  "sec_rd=%llu sec_wr=%llu atapi_blocks=%llu "
				                  "cmd_seq=%llu (count=%llu of %llu)",
				                  (unsigned long long)(io_now - d->srst_io_mark),
				                  (unsigned)d->cur_cmd,
				                  (unsigned long long)d->sectors_read,
				                  (unsigned long long)d->sectors_written,
				                  (unsigned long long)(d->atapi.blocks_read +
				                                       d->atapi.blocks_written),
				                  (unsigned long long)d->command_seq,
				                  (unsigned long long)s_ata_err.srst_after_io,
				                  (unsigned long long)s_ata_err.srst);
			}
			d->srst_io_mark = io_now;
			if (s_pio_obs.enabled) s_pio_obs.invalidate();
			flush_pending_write_batch(d);
			cancel_disk_dma(d);
			d->cur_cmd = 0; d->is_write_xfer = 0;
			d->data_idx = d->data_len = 0;
			d->error = 0;
			d->status = ATA_SR_DRDY | ATA_SR_DSC;
			d->seccount = 1; d->lba_low = 1;
			d->lba_mid = d->lba_high = 0;
			d->atapi_packet_phase = 0;
			// Reset cancels transport notifications from the pre-reset command
			// epoch; media/UNIT ATTENTION state remains owned by AtapiDevice.
			d->atapi_media_irq_deferred = 0;
			// ATA/ATAPI-5 resets Removable Media Status Notification to disabled.
			// Media presence survives controller reset; notification policy does not.
			d->slave_media_status_enabled = 0;
			d->slave_media_locked = 0;
			// §6.11.1: a software reset is a way out of Sleep; both devices on
			// the cable see SRST, so both return to Active.
			d->pm_state[0] = d->pm_state[1] = ATA_PM_ACTIVE;
			clear_all_irq(d);
		}
		// #2604 witness: setting nIEN while INTRQ is asserted drops the line
		// with no IACK. Why: the ROM ATA driver masks interrupts around its
		// polling; if that lands between our edge and the PIC taking it, the
		// completion is lost and the boot-volume search spins. Observation
		// only. It does NOT show the PIC had not latched the edge already
		// (the OpenPIC may hold it), nor that the guest wanted the interrupt.
		if ((b & ATA_DC_NIEN) && !(d->devctrl & ATA_DC_NIEN) && d->irq_asserted) {
			s_ata_err.nien_lowered++;
			StorageErrReceipt(&s_ata_printed_nien, &s_ata_err.suppressed, "[ATA-ERR]",
			                  "irq-lowered-by-nien",
			                  "[ATA-ERR] irq-lowered-by-nien dev=%u owner_dev=%u cmd=0x%02x "
			                  "cmd_seq=%llu (count=%llu)",
			                  (unsigned)((d->device & ATA_DEV_DRV) ? 1 : 0),
			                  (unsigned)d->irq_owner_dev, (unsigned)d->last_cmd,
			                  (unsigned long long)d->command_seq,
			                  (unsigned long long)s_ata_err.nien_lowered);
		}
		d->devctrl = b;
		update_irq(d);                 // nIEN changes gate a pending INTRQ
		break;
	default:
		latch_warn(d, "ata: write of unknown taskfile offset");
		break;
	}
}

// ---------------------------------------------------------------------------
// Formatter (safe threads only — never bus paths)

size_t AtaFormatStats(const AtaDevice *d, char *buf, size_t buflen)
{
	int n = snprintf(buf, buflen,
	    "reads=%llu writes=%llu identify=%llu init_params=%llu read=%llu write=%llu "
	    "set_features=%llu/%llu sec_rd=%llu sec_wr=%llu bad_cmd=%llu aborts=%llu berr=%llu "
	    "order=EC@%llu>91@%llu>20@%llu:%s "
	    "geom=%u/%u "
	    "slave_sel=%llu absent_slave_cmd=%llu "
	    "slave_cmd=%llu identify=%llu init_params=%llu read=%llu write=%llu "
	    "sec_rd=%llu sec_wr=%llu status=0x%02x cmd=0x%02x "
	    "irq=%u pending=%u raises=%llu lowers=%llu media_deferred=%u "
	    "timing=0x%08x reads=%llu writes=%llu "
	    "removable=%u media=%u notify=%u locked=%u status_cmd=%llu eject=%llu eject_attempt=%llu lock=%llu unlock=%llu "
	    "proc_short_rd=%llu proc_short_zero_B=%llu proc_host_rd_fail=%llu "
	    "proc_srst=%llu proc_srst_after_io=%llu proc_data_abort=%llu "
	    "proc_abandon=%llu proc_unsup_after_io=%llu proc_sf_refused=%llu proc_idpkt_refused=%llu "
	    "proc_irq_cleared_before_iack=%llu proc_nien_lowered=%llu "
	    "intrq=%s dev_pending=%u/%u media_pending=%u reselect_raises=%llu deselect_parks=%llu "
	    "pm=%s pm_state=%u/%u pm_cmds=%llu pm_wakes=%llu pm_sleep_aborts=%llu pkt_xfer_mode_ok=%llu",
	    (unsigned long long)d->reads, (unsigned long long)d->writes,
	    (unsigned long long)d->identify_cmds,
	    (unsigned long long)d->init_params_cmds,
	    (unsigned long long)d->read_cmds,
	    (unsigned long long)d->write_cmds,
	    (unsigned long long)d->set_features_ok,
	    (unsigned long long)d->set_features_cmds,
	    (unsigned long long)d->sectors_read,
	    (unsigned long long)d->sectors_written, (unsigned long long)d->bad_cmds,
	    (unsigned long long)d->aborts, (unsigned long long)d->backend_errors,
	    (unsigned long long)d->first_identify_seq,
	    (unsigned long long)d->first_init_params_seq,
	    (unsigned long long)d->first_read_seq,
	    (d->first_identify_seq && d->first_init_params_seq > d->first_identify_seq &&
	     d->first_read_seq > d->first_init_params_seq) ? "PASS" : "FAIL",
	    (unsigned)d->active_heads, (unsigned)d->active_sectors_per_track,
	    (unsigned long long)d->slave_selects,
	    (unsigned long long)d->slave_commands,
	    (unsigned long long)d->present_slave_commands,
	    (unsigned long long)d->present_slave_identify_cmds,
	    (unsigned long long)d->present_slave_init_params_cmds,
	    (unsigned long long)d->present_slave_read_cmds,
	    (unsigned long long)d->present_slave_write_cmds,
	    (unsigned long long)d->present_slave_sectors_read,
	    (unsigned long long)d->present_slave_sectors_written,
	    (unsigned)d->status, (unsigned)d->cur_cmd,
	    (unsigned)d->irq_asserted, (unsigned)d->irq_pending,
	    (unsigned long long)d->irq_raises, (unsigned long long)d->irq_lowers,
	    (unsigned)d->atapi_media_irq_deferred,
	    (unsigned)d->timing_config,
	    (unsigned long long)d->timing_reads,
	    (unsigned long long)d->timing_writes,
	    (unsigned)d->slave_removable,
	    (unsigned)d->slave_media_present,
	    (unsigned)d->slave_media_status_enabled,
	    (unsigned)d->slave_media_locked,
	    (unsigned long long)d->removable_status_cmds,
	    (unsigned long long)d->removable_eject_ok,
	    (unsigned long long)d->removable_eject_cmds,
	    (unsigned long long)d->removable_lock_cmds,
	    (unsigned long long)d->removable_unlock_cmds,
	    // #2524: process-wide host short/failed reads across ATA file backends
	    // (berr above already counts this device's backend failures).
	    (unsigned long long)s_ata_err.short_reads,
	    (unsigned long long)s_ata_err.short_zero_bytes,
	    (unsigned long long)s_ata_err.host_read_fails,
	    (unsigned long long)s_ata_err.srst,
	    (unsigned long long)s_ata_err.srst_after_io,
	    (unsigned long long)s_ata_err.data_aborts,
	    (unsigned long long)s_ata_err.abandons,
	    (unsigned long long)s_ata_err.unsupported_after_io,
	    (unsigned long long)s_ata_err.setfeatures_refused,
	    (unsigned long long)s_ata_err.identify_on_packet_refused,
	    (unsigned long long)s_ata_err.irq_cleared_before_iack,
	    (unsigned long long)s_ata_err.nien_lowered,
	    d->per_device_irq ? "per-device" : "shared",
	    (unsigned)d->dev_irq_pending[0], (unsigned)d->dev_irq_pending[1],
	    (unsigned)d->media_irq_pending,
	    (unsigned long long)d->irq_reselect_raises,
	    (unsigned long long)d->irq_deselect_parks,
	    d->power_cmds ? "on" : "off",
	    (unsigned)d->pm_state[0], (unsigned)d->pm_state[1],
	    (unsigned long long)d->pm_cmds, (unsigned long long)d->pm_wakes,
	    (unsigned long long)d->pm_sleep_aborts,
	    (unsigned long long)d->pkt_xfer_mode_ok);
	// #2524: only when packet DMA is on, so the default summary is unchanged.
	if (n >= 0 && (size_t)n < buflen && d->atapi_dma) {
		const int m = snprintf(buf + n, buflen - (size_t)n,
		    " atapi_dma=on dma_not_ready=%llu",
		    (unsigned long long)d->atapi_dma_not_ready);
		if (m > 0)
			n += m;
	}
	// Fixed-disk MWDMA stats only when NS_M18_ATA_DISK_DMA=1 so default summary is unchanged.
	if (n >= 0 && (size_t)n < buflen && d->disk_dma) {
		const int m = snprintf(buf + n, buflen - (size_t)n,
		    " disk_dma=on mwdma=%d/%d read_dma=%llu write_dma=%llu "
		    "dma_sec_rd=%llu dma_sec_wr=%llu disk_dma_not_ready=%llu disk_dma_aborts=%llu",
		    d->disk_mwdma_selected[0] ? (int)d->disk_mwdma_selected[0] - 1 : -1,
		    d->disk_mwdma_selected[1] ? (int)d->disk_mwdma_selected[1] - 1 : -1,
		    (unsigned long long)d->read_dma_cmds,
		    (unsigned long long)d->write_dma_cmds,
		    (unsigned long long)d->dma_sectors_read,
		    (unsigned long long)d->dma_sectors_written,
		    (unsigned long long)d->disk_dma_not_ready,
		    (unsigned long long)d->disk_dma_aborts);
		if (m > 0)
			n += m;
	}
	return (n < 0) ? 0 : (size_t)n;
}

// ---------------------------------------------------------------------------
#ifdef SS_ATA_OVERLAY
namespace ata_overlay {
#include "ata_overlay_data.h"

// Only the canonical seven-entry synthetic map is eligible. Compare the
// generator's own bytes after normalizing the disk count and the three
// fields that refresh-driver changes. Never infer ownership from a name.
static uint32_t be32(const uint8_t *p)
{
	return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (p[2] << 8) | p[3];
}

static int prepare(int fd, uint64_t sectors, uint8_t *prefix)
{
	const char *enabled = getenv("NS_ATA_DRIVER_OVERLAY");
	if ((enabled && !strcmp(enabled, "0")) || sectors < 147) return 0;
	// Never silently fall back to an old driver on an interrupted or failed read.
	for (size_t done = 0; done < 128 * 512;) {
		ssize_t n = pread(fd, prefix + done, 128 * 512 - done, done);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return -1;
		done += n;
	}
	// Block zero permits both total and total-1. ddSize at 22 counts
	// sectors, while pmBootSize at 96 counts bytes (tools/apm.py).
	const uint64_t blocks = be32(prefix + 4);
	const unsigned n = (prefix[22] << 8) | prefix[23];
	uint8_t *entry = prefix + 2 * 512;
	uint8_t *body = prefix + 64 * 512;
	if ((blocks != sectors && blocks + 1 != sectors) || !n || n > 64 ||
	    be32(entry + 96) != n * 512) return 0;
	// graft_hfs(reuse_free=True) replaces the trailing free entry with a
	// second HFS volume appended after the original 16 free blocks.
	const uint8_t *hfs = prefix + 6 * 512, *tail = hfs + 512;
	const uint64_t count = be32(hfs + 12), next = 128 + count;
	const bool graft = !memcmp(tail + 48, "Apple_HFS", 10);
	if (memcmp(hfs, "PM", 2) || be32(hfs + 4) != 7 || be32(hfs + 8) != 128 ||
	    memcmp(hfs + 48, "Apple_HFS", 10) || count < 3 ||
	    memcmp(tail, "PM", 2) || be32(tail + 4) != 7 ||
	    be32(tail + 8) != next + (graft ? 16 : 0) ||
	    uint64_t(be32(tail + 8)) + be32(tail + 12) != sectors) return 0;
	if (graft ? (blocks + 1 != sectors || !be32(tail + 12))
	          : (memcmp(tail + 48, "Apple_Free", 11) || be32(tail + 12) != 16)) return 0;
	char hash[65];
	rom_identity_sha256_hex(body, n * 512, hash);
	bool known = false;
	for (const char *id : stale_hashes) known |= !strcmp(id, hash);
	if (!known) return 0;
	uint16_t sum = 0;
	for (unsigned i = 0; i < n * 512; ++i) {
		sum += body[i];
		sum = (sum << 1) | (sum >> 15);
	}
	if (be32(entry + 116) != sum) return 0;
	memcpy(prefix + 22, mapping + 22, 2);
	memcpy(entry + 96, mapping + 1024 + 96, 4);
	memcpy(entry + 116, mapping + 1024 + 116, 4);
	if (memcmp(prefix, mapping, 4) ||
	    memcmp(prefix + 8, mapping + 8, sizeof(mapping) - 8)) return 0;
	// Growth may consume only unused, zero-filled reserve.
	for (unsigned i = n * 512; i < sizeof(payload); ++i)
		if (body[i]) return 0;
	memset(body, 0, n * 512);
	memcpy(body, payload, sizeof(payload));
	fprintf(stderr, "[ATA-OVERLAY] source=%s sectors=%u->%zu\n", hash, n, sizeof(payload)/512);
	return 64 + (n > sizeof(payload)/512 ? n : sizeof(payload)/512);
}
} // namespace ata_overlay
#endif

struct AtaFileBackend {
	// The driver overlay owns only sectors 0, 2 and [64,end).
	uint8_t *overlay;
	unsigned overlay_end;
	int fd;
	int read_only;
	// Observation-only storage-spike counters. Keep them in the backend so the
	// measured time is the host syscall itself, not the guest's PIO/MMIO work.
	// read_calls/write_calls count host syscalls (single-sector or batched);
	// read_bytes/write_bytes count guest-visible 512-byte sector bytes moved
	// (an EOF short read is zero-filled and remains a full sector).
	// ATA bus callbacks and backend close are serialized by the emulator; these
	// diagnostic counters therefore intentionally do not pay for atomics.
	uint64_t read_calls, write_calls;
	uint64_t read_bytes, write_bytes;
	uint64_t read_ns, write_ns;
	uint64_t sequential_reads, sequential_writes;
	uint64_t last_read_lba, last_write_lba;
	int have_read_lba, have_write_lba;
	int clock_valid;
	// #3242: per-command multi-sector staging buffer (max LBA28 Sector Count
	// = 256 sectors = 128 KiB). Allocated once at AtaBackendOpenFile so bus
	// paths never malloc and AtaDevice stays small.
	uint8_t batch_buf[256u * ATA_SECTOR_SIZE];
};

static uint8_t *file_backend_batch_buf(const AtaBackend *be)
{
	return ((AtaFileBackend *)be->opaque)->batch_buf;
}

static bool storage_io_profile_enabled()
{
	static int enabled = -1;
	if (enabled < 0) {
		const char *e = getenv("NS_STORAGE_IO_PROFILE");
		enabled = (e && *e && strcmp(e, "0") != 0) ? 1 : 0;
	}
	return enabled != 0;
}

static bool storage_profile_now_ns(uint64_t *out)
{
	struct timespec ts;
	if (!out || clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return false;
	*out = (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
	return true;
}

// A single path for PIO, DMA and single-sector callbacks prevents reads
// from mixing driver versions. A partial write also invalidates the view.
static void overlay_io(AtaFileBackend *f, uint64_t lba, size_t bytes, uint8_t *read_buf)
{
	if (!f->overlay_end || lba >= f->overlay_end) return;
	for (size_t off = 0; off < bytes && lba < f->overlay_end; off += 512, ++lba) {
		if (lba != 0 && lba != 2 && lba < 64) continue;
		if (!read_buf) {
			f->overlay_end = 0;
			return;
		}
		memcpy(read_buf + off, f->overlay + lba * 512, 512);
	}
}

static int file_read_sector(void *opaque, uint64_t lba, uint8_t *buf512)
{
	return file_read_sectors(opaque, lba, 1, buf512);
}

static int file_read_sectors(void *opaque, uint64_t lba, uint32_t count, uint8_t *buf)
{
	AtaFileBackend *f = (AtaFileBackend *)opaque;
	const size_t total = (size_t)count * ATA_SECTOR_SIZE;
	off_t pos = (off_t)lba * (off_t)ATA_SECTOR_SIZE;
	const bool profile = storage_io_profile_enabled();
	uint64_t t0 = 0, t1 = 0;
	const bool clock_ok = !profile || storage_profile_now_ns(&t0);
	size_t done = 0;
	while (done < total) {
		ssize_t r = pread(f->fd, buf + done, total - done, pos + (off_t)done);
		if (r < 0) {
			if (errno == EINTR) continue;
			const int err = errno;
			if (profile) {
				f->read_calls++;
				f->read_bytes += total;
				if (!clock_ok || !storage_profile_now_ns(&t1)) f->clock_valid = 0;
				else f->read_ns += t1 - t0;
				if (f->have_read_lba && lba == f->last_read_lba + 1) f->sequential_reads++;
				f->last_read_lba = lba + count - 1;
				f->have_read_lba = 1;
			}
			s_ata_err.host_read_fails++;
			StorageErrReceipt(&s_ata_printed_host_fail, &s_ata_err.suppressed, "[ATA-ERR]",
			                  "host-read-fail",
			                  "[ATA-ERR] host-read-fail lba=%llu want=%u errno=%d (count=%llu)",
			                  (unsigned long long)lba, (unsigned)total, err,
			                  (unsigned long long)s_ata_err.host_read_fails);
			return -1;
		}
		if (r == 0) {
			const uint64_t zeroed = total - done;
			s_ata_err.short_reads++;
			s_ata_err.short_zero_bytes += zeroed;
			StorageErrReceipt(&s_ata_printed_short, &s_ata_err.suppressed, "[ATA-ERR]",
			                  "short-read",
			                  "[ATA-ERR] short-read lba=%llu want=%u got=%lld zero_filled=%llu "
			                  "(count=%llu)",
			                  (unsigned long long)lba, (unsigned)total, (long long)done,
			                  (unsigned long long)zeroed,
			                  (unsigned long long)s_ata_err.short_reads);
			memset(buf + done, 0, total - done);
			break;
		}
		done += (size_t)r;
	}
	if (profile) {
		f->read_calls++;
		f->read_bytes += total;
		if (!clock_ok || !storage_profile_now_ns(&t1)) f->clock_valid = 0;
		else f->read_ns += t1 - t0;
		if (f->have_read_lba && lba == f->last_read_lba + 1) f->sequential_reads++;
		f->last_read_lba = lba + count - 1;
		f->have_read_lba = 1;
	}
	overlay_io(f, lba, total, buf);
	return 0;
}

static int file_write_sector(void *opaque, uint64_t lba, const uint8_t *buf512)
{
	return file_write_sectors(opaque, lba, 1, buf512);
}

static int file_write_sectors(void *opaque, uint64_t lba, uint32_t count, const uint8_t *buf)
{
	AtaFileBackend *f = (AtaFileBackend *)opaque;
	if (f->read_only || count == 0) return -1;
	const size_t total = (size_t)count * ATA_SECTOR_SIZE;
	off_t pos = (off_t)lba * (off_t)ATA_SECTOR_SIZE;
	const bool profile = storage_io_profile_enabled();
	uint64_t t0 = 0, t1 = 0;
	const bool clock_ok = !profile || storage_profile_now_ns(&t0);
	size_t done = 0;
	while (done < total) {
		ssize_t w = pwrite(f->fd, buf + done, total - done, pos + (off_t)done);
		if (w < 0) {
			if (errno == EINTR) continue;
			break;
		}
		if (w == 0) break;
		done += (size_t)w;
	}
	if (profile) {
		f->write_calls++;
		f->write_bytes += total;
		if (!clock_ok || !storage_profile_now_ns(&t1)) f->clock_valid = 0;
		else f->write_ns += t1 - t0;
		if (f->have_write_lba && lba == f->last_write_lba + 1) f->sequential_writes++;
		f->last_write_lba = lba + count - 1;
		f->have_write_lba = 1;
	}
	overlay_io(f, lba, done, NULL);
	return (done == total) ? 0 : -1;
}

/* Back the ATA disk with a host image file (NS_M18_ATA_IMAGE). By default this is a raw
 * 512-byte sector transport. Only the #70 overlay recognizes generated disks.
 * On the HEAVY (real-ROM) boot path, the ROM's `.ATALoad` expects an Apple Partition Map
 * with an `Apple_Driver_ATA` partition to load the disk driver from, plus a bootable
 * `Apple_HFS` partition. So a bare-HFS disk (no APM) or a Mac ISO (APM but ATAPI/CD
 * drivers) will read fine here yet fail to register/boot upstream. The format matrix,
 * why, and the bridges for booting plain HFS volumes / auto-detecting + booting ISOs
 * live in docs/newworld-boot/BOOT-MEDIA-FORMATS.md (and the boot-device selection in
 * docs/newworld-boot/GETSTARTUPDEVICE-BOOTPATH.md). */
int AtaBackendOpenFile(const char *path, AtaBackend *out)
{
	if (!path || !out) return -1;
	int ro = 0;
	int fd = open(path, O_RDWR);
	if (fd < 0) {
		fd = open(path, O_RDONLY);   // fall back to read-only
		if (fd < 0) return -1;
		ro = 1;
	}
	off_t size = lseek(fd, 0, SEEK_END);
	/* ATA exposes complete 512-byte sectors only.  Refusing an empty or
	 * truncated host file avoids advertising a phantom device which IDENTIFYs
	 * successfully but can never serve sector zero. */
	if (size <= 0 || (size % ATA_SECTOR_SIZE) != 0) { close(fd); return -1; }

	AtaFileBackend *f = (AtaFileBackend *)malloc(sizeof(*f));   // init-time only
	if (!f) { close(fd); return -1; }
	memset(f, 0, sizeof(*f));
	f->fd = fd;
	f->read_only = ro;
	f->clock_valid = 1;
#ifdef SS_ATA_OVERLAY
	// Reuse idle staging storage for validation. Only matching disks keep a copy.
	const int end = ata_overlay::prepare(fd, size / 512, f->batch_buf);
	if (end < 0) { close(fd); free(f); return -1; }
	f->overlay_end = end;
	if (f->overlay_end) {
		f->overlay = (uint8_t *)malloc(f->overlay_end * 512);
		if (!f->overlay) { close(fd); free(f); return -1; }
		memcpy(f->overlay, f->batch_buf, f->overlay_end * 512);
	}
#endif

	memset(out, 0, sizeof(*out));
	out->opaque = f;
	out->read_sector = file_read_sector;
	out->write_sector = ro ? NULL : file_write_sector;
	out->total_sectors = (uint64_t)size / ATA_SECTOR_SIZE;
	out->read_only = ro;
	return 0;
}

void AtaBackendCloseFile(AtaBackend *b)
{
	if (!b || !b->opaque) return;
	AtaFileBackend *f = (AtaFileBackend *)b->opaque;
	if (storage_io_profile_enabled())
		fprintf(stderr,
		        "[ATA-BACKEND-PROFILE] reads=%llu bytes=%llu host_ns=%llu sequential=%llu "
		        "writes=%llu bytes=%llu host_ns=%llu sequential=%llu\n",
		        (unsigned long long)f->read_calls,
		        (unsigned long long)f->read_bytes,
		        (unsigned long long)f->read_ns,
		        (unsigned long long)f->sequential_reads,
		        (unsigned long long)f->write_calls,
		        (unsigned long long)f->write_bytes,
		        (unsigned long long)f->write_ns,
		        (unsigned long long)f->sequential_writes);
	if (f->fd >= 0) close(f->fd);
	free(f->overlay);
	free(f);
	b->opaque = NULL;
}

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

bool AtaBackendFlushFile(const AtaBackend *b)
{
	if (!b || !b->opaque || b->read_sector != file_read_sector)
		return true;
	const AtaFileBackend *f = (const AtaFileBackend *)b->opaque;
	if (f->read_only || f->fd < 0)
		return true;
	return flush_fd_durable(f->fd);
}

static void disarm_file_overlay(AtaBackend *b)
{
	if (!b || !b->opaque || b->read_sector != file_read_sector)
		return;
	AtaFileBackend *f = (AtaFileBackend *)b->opaque;
	free(f->overlay);
	f->overlay = NULL;
	f->overlay_end = 0;
}

bool AtaBackendOverlayActive(const AtaBackend *b)
{
	if (!b || !b->opaque || b->read_sector != file_read_sector)
		return false;
	const AtaFileBackend *f = (const AtaFileBackend *)b->opaque;
	return f->overlay != NULL && f->overlay_end != 0;
}

void AtaBackendDisarmOverlay(AtaBackend *b)
{
	disarm_file_overlay(b);
}

bool AtaBackendArmTestOverlay(AtaBackend *b, const uint8_t *sectors, unsigned overlay_end)
{
	if (!b || !b->opaque || b->read_sector != file_read_sector || !sectors)
		return false;
	// Overlay digest hashes sectors 0, 2, and [64, overlay_end).
	if (overlay_end < 65u || overlay_end > 256u || overlay_end > b->total_sectors)
		return false;
	AtaFileBackend *f = (AtaFileBackend *)b->opaque;
	const size_t bytes = (size_t)overlay_end * ATA_SECTOR_SIZE;
	uint8_t *copy = (uint8_t *)malloc(bytes);
	if (!copy)
		return false;
	memcpy(copy, sectors, bytes);
	free(f->overlay);
	f->overlay = copy;
	f->overlay_end = overlay_end;
	return true;
}

bool AtaBackendCaptureProfile(const AtaBackend *b, AtaBackendProfileSnapshot *out)
{
	if (!out) return false;
	memset(out, 0, sizeof(*out));
	/* AtaBackend is public and unit fixtures install arbitrary opaque objects.
	 * Function identity is the only durable runtime tag for our private file
	 * layout; omitting it would reinterpret a test/custom backend as a host fd. */
	if (!b || !b->opaque || b->read_sector != file_read_sector ||
	    !storage_io_profile_enabled()) return false;
	const AtaFileBackend *f = (const AtaFileBackend *)b->opaque;
	out->clock_valid = f->clock_valid != 0;
	out->read_calls = f->read_calls;
	out->write_calls = f->write_calls;
	out->read_bytes = f->read_bytes;
	out->write_bytes = f->write_bytes;
	out->read_ns = f->read_ns;
	out->write_ns = f->write_ns;
	out->sequential_reads = f->sequential_reads;
	out->sequential_writes = f->sequential_writes;
	return true;
}

bool AtaHasInFlightDMA(const AtaDevice *d)
{
	if (!d)
		return false;
	return d->dma_active != 0 ||
	       AtaAtapiDmaActive(d) != 0 ||
	       (d->atapi_present != 0 && AtapiHasInFlightDMA(&d->atapi));
}

static const uint32_t kAtaStateTag = 0x30415441u; /* "ATA0" */
// The snapshot manifest pins the backing files. Pin the substituted sectors
// separately in slot order, since the same files can yield different reads
// after an upgrade or with the overlay disabled. Raw devices keep v1 verbatim.
static bool snapshot_overlay_digest(const AtaDevice &d, char digest[65])
{
	digest[0] = 0;
	DeviceStateWriter view;
	for (const AtaBackend *be : {&d.backend, &d.slave_backend}) {
		if (be->read_sector != file_read_sector || !be->opaque) continue;
		const AtaFileBackend *f = (const AtaFileBackend *)be->opaque;
		if (!f->overlay) continue;
		// After invalidation RAM may still contain the substituted driver.
		if (!f->overlay_end || f->overlay_end <= 64u) return false;
		view.WriteU8(be == &d.backend ? 0 : 1);
		view.WriteU32(f->overlay_end);
		view.WriteBytes(f->overlay, 512);
		view.WriteBytes(f->overlay + 2 * 512, 512);
		view.WriteBytes(f->overlay + 64 * 512, (f->overlay_end - 64) * 512);
	}
	if (view.Size()) rom_identity_sha256_hex(view.Bytes(), view.Size(), digest);
	return true;
}

bool AtaDevice::SaveState(DeviceStateWriter &w) const
{
	// An acknowledged PIO sector can still live only in the file batch
	// buffer. Neither snapshot version serializes it. Retry after the flush.
	if (batch_is_write && batch_sector_idx) return false;
	char digest[65];
	if (!snapshot_overlay_digest(*this, digest)) return false;
	if (this->data_len > ATA_SECTOR_SIZE || this->data_idx > this->data_len)
		return false;

	if (!w.BeginBlock(kAtaStateTag, digest[0] ? 2 : 1) ||
	    (digest[0] && !w.WriteBytes(digest, 64)))
		return false;
	if (!w.WriteU32(this->base) ||
	    !w.WriteU8(this->slave_present) ||
	    !w.WriteU8(this->atapi_present) ||
	    !w.WriteU8(this->atapi_device) ||
	    !w.WriteU8(this->features) ||
	    !w.WriteU8(this->error) ||
	    !w.WriteU8(this->seccount) ||
	    !w.WriteU8(this->lba_low) ||
	    !w.WriteU8(this->lba_mid) ||
	    !w.WriteU8(this->lba_high) ||
	    !w.WriteU8(this->device) ||
	    !w.WriteU8(this->status) ||
	    !w.WriteU8(this->devctrl) ||
	    !w.WriteU32(this->data_idx) ||
	    !w.WriteU32(this->data_len) ||
	    !w.WriteBytes(this->buf, this->data_len) ||
	    !w.WriteU8(this->cur_cmd) ||
	    !w.WriteU8(this->is_write_xfer) ||
	    !w.WriteU8(this->atapi_packet_phase) ||
	    !w.WriteU8(this->atapi_probe_step) ||
	    !w.WriteBytes(this->atapi_cdb, sizeof(this->atapi_cdb)) ||
	    !w.WriteU64(this->cur_lba) ||
	    !w.WriteU32(this->sectors_left) ||
	    !w.WriteU8(this->active_heads) ||
	    !w.WriteU8(this->active_sectors_per_track) ||
	    !w.WriteU8(this->warned) ||
	    !w.WriteU8(this->irq_pending) ||
	    !w.WriteU8(this->irq_asserted) ||
	    !w.WriteU8(this->transfer_mode) ||
	    !w.WriteU8(this->write_cache_enabled) ||
	    !w.WriteU8(this->read_lookahead_enabled) ||
	    !w.WriteU32(this->timing_config) ||
	    !w.WriteU8(this->atapi_media_irq_deferred) ||
	    !w.WriteU8(this->slave_removable) ||
	    !w.WriteU8(this->slave_media_present) ||
	    !w.WriteU8(this->slave_media_changed) ||
	    !w.WriteU8(this->slave_media_status_enabled) ||
	    !w.WriteU8(this->slave_media_locked) ||
	    !w.WriteU8(this->absent_slave_features) ||
	    !w.WriteU8(this->absent_slave_seccount) ||
	    !w.WriteU8(this->absent_slave_lba_low) ||
	    !w.WriteU8(this->absent_slave_lba_mid) ||
	    !w.WriteU8(this->absent_slave_lba_high) ||
	    !w.WriteU64(this->srst_io_mark) ||
	    !w.WriteU8(this->irq_owner) ||
	    !w.WriteU8(this->irq_owner_dev) ||
	    !w.WriteU8(this->irq_iack_known) ||
	    !w.WriteU8(this->last_cmd) ||
	    !w.WriteU64(this->irq_iacks_at_raise) ||
	    !w.WriteU8(this->per_device_irq) ||
	    !w.WriteU8(this->dev_irq_pending[0]) ||
	    !w.WriteU8(this->dev_irq_pending[1]) ||
	    !w.WriteU8(this->media_irq_pending) ||
	    !w.WriteU8(this->power_cmds) ||
	    !w.WriteU8(this->pm_state[0]) ||
	    !w.WriteU8(this->pm_state[1]) ||
	    !w.WriteU8(this->atapi_dma) ||
	    !w.WriteU8(this->atapi_pkt_dma) ||
	    !w.WriteU8(this->disk_dma) ||
	    !w.WriteU8(this->disk_mwdma_selected[0]) ||
	    !w.WriteU8(this->disk_mwdma_selected[1]) ||
	    !w.WriteU8(this->dma_active) ||
	    !w.WriteU8(this->dma_dev) ||
	    !w.WriteU64(this->dma_start_lba) ||
	    !w.WriteU32(this->dma_total_bytes) ||
	    !w.WriteU32(this->dma_offset) ||
	    !w.WriteU64(this->reads) ||
	    !w.WriteU64(this->writes) ||
	    !w.WriteU64(this->identify_cmds) ||
	    !w.WriteU64(this->init_params_cmds) ||
	    !w.WriteU64(this->read_cmds) ||
	    !w.WriteU64(this->write_cmds) ||
	    !w.WriteU64(this->bad_cmds) ||
	    !w.WriteU64(this->aborts) ||
	    !w.WriteU64(this->sectors_read) ||
	    !w.WriteU64(this->sectors_written) ||
	    !w.WriteU64(this->backend_errors) ||
	    !w.WriteU64(this->command_seq) ||
	    !w.WriteU64(this->first_identify_seq) ||
	    !w.WriteU64(this->first_init_params_seq) ||
	    !w.WriteU64(this->first_read_seq) ||
	    !w.WriteU64(this->slave_selects) ||
	    !w.WriteU64(this->slave_commands) ||
	    !w.WriteU64(this->irq_raises) ||
	    !w.WriteU64(this->irq_lowers) ||
	    !w.WriteU64(this->set_features_cmds) ||
	    !w.WriteU64(this->set_features_ok) ||
	    !w.WriteU64(this->identify_packet_cmds) ||
	    !w.WriteU64(this->packet_cmds) ||
	    !w.WriteU64(this->timing_reads) ||
	    !w.WriteU64(this->timing_writes) ||
	    !w.WriteU64(this->present_slave_commands) ||
	    !w.WriteU64(this->present_slave_identify_cmds) ||
	    !w.WriteU64(this->present_slave_init_params_cmds) ||
	    !w.WriteU64(this->present_slave_read_cmds) ||
	    !w.WriteU64(this->present_slave_write_cmds) ||
	    !w.WriteU64(this->present_slave_sectors_read) ||
	    !w.WriteU64(this->present_slave_sectors_written) ||
	    !w.WriteU64(this->removable_status_cmds) ||
	    !w.WriteU64(this->removable_eject_cmds) ||
	    !w.WriteU64(this->removable_eject_ok) ||
	    !w.WriteU64(this->removable_lock_cmds) ||
	    !w.WriteU64(this->removable_unlock_cmds) ||
	    !w.WriteU64(this->irq_reselect_raises) ||
	    !w.WriteU64(this->irq_deselect_parks) ||
	    !w.WriteU64(this->pm_cmds) ||
	    !w.WriteU64(this->pm_wakes) ||
	    !w.WriteU64(this->pm_sleep_aborts) ||
	    !w.WriteU64(this->pm_device_resets) ||
	    !w.WriteU64(this->pkt_xfer_mode_ok) ||
	    !w.WriteU64(this->atapi_dma_not_ready) ||
	    !w.WriteU64(this->batch_read_syscalls) ||
	    !w.WriteU64(this->batch_write_syscalls) ||
	    !w.WriteU64(this->read_dma_cmds) ||
	    !w.WriteU64(this->write_dma_cmds) ||
	    !w.WriteU64(this->dma_sectors_read) ||
	    !w.WriteU64(this->dma_sectors_written) ||
	    !w.WriteU64(this->disk_dma_not_ready) ||
	    !w.WriteU64(this->disk_dma_aborts))
		return false;

	if (!this->atapi.SaveState(w))
		return false;

	return w.EndBlock();
}

bool AtaDevice::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	uint32_t tag = 0;
	uint16_t version = 0;
	if (!r.ReadAnyBlock(&tag, &version, NULL, &sub) || tag != kAtaStateTag)
		return false;

	const bool disarm_overlay_after_load = (version == 1u);
	if (version == 2u) {
		char saved[64];
		if (!sub.ReadBytes(saved, sizeof(saved)))
			return false;
		char digest[65];
		if (!snapshot_overlay_digest(*this, digest)) {
			fprintf(stderr,
			        "[ATA-SNAPSHOT] LoadState mismatch: snapshot requires active ATA driver "
			        "overlay (digest %.12s...) but current backend overlay was invalidated\n",
			        saved);
			return false;
		}
		if (!digest[0]) {
			fprintf(stderr,
			        "[ATA-SNAPSHOT] LoadState mismatch: snapshot requires active ATA driver "
			        "overlay (digest %.12s...) but current backend has no active overlay\n",
			        saved);
			return false;
		}
		if (memcmp(saved, digest, sizeof(saved)) != 0) {
			fprintf(stderr,
			        "[ATA-SNAPSHOT] LoadState mismatch: snapshot overlay digest %.12s... "
			        "differs from current backend overlay digest %.12s...\n",
			        saved, digest);
			return false;
		}
	} else if (version != 1u) {
		return false;
	}

	uint32_t base_v = 0, data_idx_v = 0, data_len_v = 0, sectors_left_v = 0;
	uint32_t timing_config_v = 0, dma_total_bytes_v = 0, dma_offset_v = 0;
	uint8_t slave_present_v = 0, atapi_present_v = 0, atapi_device_v = 0;
	uint8_t features_v = 0, error_v = 0, seccount_v = 0;
	uint8_t lba_low_v = 0, lba_mid_v = 0, lba_high_v = 0;
	uint8_t device_v = 0, status_v = 0, devctrl_v = 0;
	uint8_t buf_v[ATA_SECTOR_SIZE];
	memset(buf_v, 0, sizeof(buf_v));
	uint8_t cur_cmd_v = 0, is_write_xfer_v = 0, atapi_packet_phase_v = 0;
	uint8_t atapi_probe_step_v = 0, atapi_cdb_v[12];
	uint64_t cur_lba_v = 0;
	uint8_t active_heads_v = 0, active_spt_v = 0, warned_v = 0;
	uint8_t irq_pending_v = 0, irq_asserted_v = 0;
	uint8_t transfer_mode_v = 0, write_cache_v = 0, read_lookahead_v = 0;
	uint8_t atapi_media_irq_deferred_v = 0;
	uint8_t slave_rem_v = 0, slave_mp_v = 0, slave_mc_v = 0, slave_ms_v = 0, slave_ml_v = 0;
	uint8_t abs_feat_v = 0, abs_sc_v = 0, abs_ll_v = 0, abs_lm_v = 0, abs_lh_v = 0;
	uint64_t srst_io_mark_v = 0, irq_iacks_at_raise_v = 0, dma_start_lba_v = 0;
	uint8_t irq_owner_v = 0, irq_owner_dev_v = 0, irq_iack_known_v = 0, last_cmd_v = 0;
	uint8_t per_device_irq_v = 0, dev_irq_pending_v[2] = {0, 0}, media_irq_pending_v = 0;
	uint8_t power_cmds_v = 0, pm_state_v[2] = {0, 0};
	uint8_t atapi_dma_v = 0, atapi_pkt_dma_v = 0;
	uint8_t disk_dma_v = 0, disk_mwdma_v[2] = {0, 0}, dma_active_v = 0, dma_dev_v = 0;

	uint64_t c_reads = 0, c_writes = 0, c_ident = 0, c_initp = 0, c_rcmds = 0, c_wcmds = 0;
	uint64_t c_bad = 0, c_aborts = 0, c_sread = 0, c_swrite = 0, c_berr = 0;
	uint64_t c_cseq = 0, c_fident = 0, c_finitp = 0, c_fread = 0;
	uint64_t c_ssel = 0, c_scmd = 0, c_irq_r = 0, c_irq_l = 0;
	uint64_t c_sf = 0, c_sf_ok = 0, c_idpkt = 0, c_pkt = 0, c_trd = 0, c_twr = 0;
	uint64_t c_ps_cmd = 0, c_ps_id = 0, c_ps_ip = 0, c_ps_rc = 0, c_ps_wc = 0;
	uint64_t c_ps_sr = 0, c_ps_sw = 0;
	uint64_t c_rem_st = 0, c_rem_ej = 0, c_rem_ej_ok = 0, c_rem_lk = 0, c_rem_ul = 0;
	uint64_t c_irq_resel = 0, c_irq_desel = 0;
	uint64_t c_pm_cmd = 0, c_pm_wake = 0, c_pm_sab = 0, c_pm_dr = 0, c_pkt_xm = 0;
	uint64_t c_atapi_dnr = 0, c_brs = 0, c_bws = 0;
	uint64_t c_rdma = 0, c_wdma = 0, c_dsr = 0, c_dsw = 0, c_ddnr = 0, c_dab = 0;

	if (!sub.ReadU32(&base_v) ||
	    !sub.ReadU8(&slave_present_v) ||
	    !sub.ReadU8(&atapi_present_v) ||
	    !sub.ReadU8(&atapi_device_v) ||
	    !sub.ReadU8(&features_v) ||
	    !sub.ReadU8(&error_v) ||
	    !sub.ReadU8(&seccount_v) ||
	    !sub.ReadU8(&lba_low_v) ||
	    !sub.ReadU8(&lba_mid_v) ||
	    !sub.ReadU8(&lba_high_v) ||
	    !sub.ReadU8(&device_v) ||
	    !sub.ReadU8(&status_v) ||
	    !sub.ReadU8(&devctrl_v) ||
	    !sub.ReadU32(&data_idx_v) ||
	    !sub.ReadU32(&data_len_v))
		return false;

	if (data_len_v > ATA_SECTOR_SIZE || data_idx_v > data_len_v)
		return false;
	if (data_len_v > 0 && !sub.ReadBytes(buf_v, data_len_v))
		return false;

	if (!sub.ReadU8(&cur_cmd_v) ||
	    !sub.ReadU8(&is_write_xfer_v) ||
	    !sub.ReadU8(&atapi_packet_phase_v) ||
	    !sub.ReadU8(&atapi_probe_step_v) ||
	    !sub.ReadBytes(atapi_cdb_v, sizeof(atapi_cdb_v)) ||
	    !sub.ReadU64(&cur_lba_v) ||
	    !sub.ReadU32(&sectors_left_v) ||
	    !sub.ReadU8(&active_heads_v) ||
	    !sub.ReadU8(&active_spt_v) ||
	    !sub.ReadU8(&warned_v) ||
	    !sub.ReadU8(&irq_pending_v) ||
	    !sub.ReadU8(&irq_asserted_v) ||
	    !sub.ReadU8(&transfer_mode_v) ||
	    !sub.ReadU8(&write_cache_v) ||
	    !sub.ReadU8(&read_lookahead_v) ||
	    !sub.ReadU32(&timing_config_v) ||
	    !sub.ReadU8(&atapi_media_irq_deferred_v) ||
	    !sub.ReadU8(&slave_rem_v) ||
	    !sub.ReadU8(&slave_mp_v) ||
	    !sub.ReadU8(&slave_mc_v) ||
	    !sub.ReadU8(&slave_ms_v) ||
	    !sub.ReadU8(&slave_ml_v) ||
	    !sub.ReadU8(&abs_feat_v) ||
	    !sub.ReadU8(&abs_sc_v) ||
	    !sub.ReadU8(&abs_ll_v) ||
	    !sub.ReadU8(&abs_lm_v) ||
	    !sub.ReadU8(&abs_lh_v) ||
	    !sub.ReadU64(&srst_io_mark_v) ||
	    !sub.ReadU8(&irq_owner_v) ||
	    !sub.ReadU8(&irq_owner_dev_v) ||
	    !sub.ReadU8(&irq_iack_known_v) ||
	    !sub.ReadU8(&last_cmd_v) ||
	    !sub.ReadU64(&irq_iacks_at_raise_v) ||
	    !sub.ReadU8(&per_device_irq_v) ||
	    !sub.ReadU8(&dev_irq_pending_v[0]) ||
	    !sub.ReadU8(&dev_irq_pending_v[1]) ||
	    !sub.ReadU8(&media_irq_pending_v) ||
	    !sub.ReadU8(&power_cmds_v) ||
	    !sub.ReadU8(&pm_state_v[0]) ||
	    !sub.ReadU8(&pm_state_v[1]) ||
	    !sub.ReadU8(&atapi_dma_v) ||
	    !sub.ReadU8(&atapi_pkt_dma_v) ||
	    !sub.ReadU8(&disk_dma_v) ||
	    !sub.ReadU8(&disk_mwdma_v[0]) ||
	    !sub.ReadU8(&disk_mwdma_v[1]) ||
	    !sub.ReadU8(&dma_active_v) ||
	    !sub.ReadU8(&dma_dev_v) ||
	    !sub.ReadU64(&dma_start_lba_v) ||
	    !sub.ReadU32(&dma_total_bytes_v) ||
	    !sub.ReadU32(&dma_offset_v) ||
	    !sub.ReadU64(&c_reads) ||
	    !sub.ReadU64(&c_writes) ||
	    !sub.ReadU64(&c_ident) ||
	    !sub.ReadU64(&c_initp) ||
	    !sub.ReadU64(&c_rcmds) ||
	    !sub.ReadU64(&c_wcmds) ||
	    !sub.ReadU64(&c_bad) ||
	    !sub.ReadU64(&c_aborts) ||
	    !sub.ReadU64(&c_sread) ||
	    !sub.ReadU64(&c_swrite) ||
	    !sub.ReadU64(&c_berr) ||
	    !sub.ReadU64(&c_cseq) ||
	    !sub.ReadU64(&c_fident) ||
	    !sub.ReadU64(&c_finitp) ||
	    !sub.ReadU64(&c_fread) ||
	    !sub.ReadU64(&c_ssel) ||
	    !sub.ReadU64(&c_scmd) ||
	    !sub.ReadU64(&c_irq_r) ||
	    !sub.ReadU64(&c_irq_l) ||
	    !sub.ReadU64(&c_sf) ||
	    !sub.ReadU64(&c_sf_ok) ||
	    !sub.ReadU64(&c_idpkt) ||
	    !sub.ReadU64(&c_pkt) ||
	    !sub.ReadU64(&c_trd) ||
	    !sub.ReadU64(&c_twr) ||
	    !sub.ReadU64(&c_ps_cmd) ||
	    !sub.ReadU64(&c_ps_id) ||
	    !sub.ReadU64(&c_ps_ip) ||
	    !sub.ReadU64(&c_ps_rc) ||
	    !sub.ReadU64(&c_ps_wc) ||
	    !sub.ReadU64(&c_ps_sr) ||
	    !sub.ReadU64(&c_ps_sw) ||
	    !sub.ReadU64(&c_rem_st) ||
	    !sub.ReadU64(&c_rem_ej) ||
	    !sub.ReadU64(&c_rem_ej_ok) ||
	    !sub.ReadU64(&c_rem_lk) ||
	    !sub.ReadU64(&c_rem_ul) ||
	    !sub.ReadU64(&c_irq_resel) ||
	    !sub.ReadU64(&c_irq_desel) ||
	    !sub.ReadU64(&c_pm_cmd) ||
	    !sub.ReadU64(&c_pm_wake) ||
	    !sub.ReadU64(&c_pm_sab) ||
	    !sub.ReadU64(&c_pm_dr) ||
	    !sub.ReadU64(&c_pkt_xm) ||
	    !sub.ReadU64(&c_atapi_dnr) ||
	    !sub.ReadU64(&c_brs) ||
	    !sub.ReadU64(&c_bws) ||
	    !sub.ReadU64(&c_rdma) ||
	    !sub.ReadU64(&c_wdma) ||
	    !sub.ReadU64(&c_dsr) ||
	    !sub.ReadU64(&c_dsw) ||
	    !sub.ReadU64(&c_ddnr) ||
	    !sub.ReadU64(&c_dab))
		return false;

	if (pm_state_v[0] > ATA_PM_SLEEP || pm_state_v[1] > ATA_PM_SLEEP ||
	    dma_active_v > 2u || dma_dev_v > 1u || dma_offset_v > dma_total_bytes_v)
		return false;

	/* Validate and load nested embedded ATAPI before committing ATA scalars. */
	if (!this->atapi.LoadState(sub) || !sub.ExpectEOF())
		return false;

	/* Commit restored guest state; preserve host backends, IRQ, dma_kick, dma_stage_buf. */
	if (disarm_overlay_after_load) {
		// Snapshot was captured without an overlay, so guest RAM already holds the
		// on-disk Apple_Driver_ATA driver; disarm any startup-armed overlay so disk
		// reads keep matching the in-RAM driver.
		disarm_file_overlay(&this->backend);
		disarm_file_overlay(&this->slave_backend);
	}
	this->base = base_v;
	this->slave_present = slave_present_v;
	this->atapi_present = atapi_present_v;
	this->atapi_device = atapi_device_v;
	this->features = features_v;
	this->error = error_v;
	this->seccount = seccount_v;
	this->lba_low = lba_low_v;
	this->lba_mid = lba_mid_v;
	this->lba_high = lba_high_v;
	this->device = device_v;
	this->status = status_v;
	this->devctrl = devctrl_v;
	memcpy(this->buf, buf_v, sizeof(this->buf));
	this->data_idx = data_idx_v;
	this->data_len = data_len_v;
	this->cur_cmd = cur_cmd_v;
	this->is_write_xfer = is_write_xfer_v;
	this->atapi_packet_phase = atapi_packet_phase_v;
	this->atapi_probe_step = atapi_probe_step_v;
	memcpy(this->atapi_cdb, atapi_cdb_v, sizeof(this->atapi_cdb));
	this->cur_lba = cur_lba_v;
	this->sectors_left = sectors_left_v;
	this->active_heads = active_heads_v;
	this->active_sectors_per_track = active_spt_v;
	this->warned = warned_v;
	this->warn_what = NULL;
	this->irq_pending = irq_pending_v;
	this->irq_asserted = irq_asserted_v;
	this->transfer_mode = transfer_mode_v;
	this->write_cache_enabled = write_cache_v;
	this->read_lookahead_enabled = read_lookahead_v;
	this->timing_config = timing_config_v;
	this->atapi_media_irq_deferred = atapi_media_irq_deferred_v;
	this->slave_removable = slave_rem_v;
	this->slave_media_present = slave_mp_v;
	this->slave_media_changed = slave_mc_v;
	this->slave_media_status_enabled = slave_ms_v;
	this->slave_media_locked = slave_ml_v;
	this->absent_slave_features = abs_feat_v;
	this->absent_slave_seccount = abs_sc_v;
	this->absent_slave_lba_low = abs_ll_v;
	this->absent_slave_lba_mid = abs_lm_v;
	this->absent_slave_lba_high = abs_lh_v;
	this->srst_io_mark = srst_io_mark_v;
	this->irq_owner = irq_owner_v;
	this->irq_owner_dev = irq_owner_dev_v;
	this->irq_iack_known = irq_iack_known_v;
	this->last_cmd = last_cmd_v;
	this->irq_iacks_at_raise = irq_iacks_at_raise_v;
	this->per_device_irq = per_device_irq_v;
	this->dev_irq_pending[0] = dev_irq_pending_v[0];
	this->dev_irq_pending[1] = dev_irq_pending_v[1];
	this->media_irq_pending = media_irq_pending_v;
	this->power_cmds = power_cmds_v;
	this->pm_state[0] = pm_state_v[0];
	this->pm_state[1] = pm_state_v[1];
	this->atapi_dma = atapi_dma_v;
	this->atapi_pkt_dma = atapi_pkt_dma_v;
	this->disk_dma = disk_dma_v;
	this->disk_mwdma_selected[0] = disk_mwdma_v[0];
	this->disk_mwdma_selected[1] = disk_mwdma_v[1];
	this->dma_active = dma_active_v;
	this->dma_dev = dma_dev_v;
	this->dma_start_lba = dma_start_lba_v;
	this->dma_total_bytes = dma_total_bytes_v;
	this->dma_offset = dma_offset_v;

	/* Clear ephemeral host-file-backend batch cursor on restore. */
	this->batch_start_lba = 0;
	this->batch_count = 0;
	this->batch_sector_idx = 0;
	this->batch_is_write = 0;
	this->batch_dev = 0;

	this->reads = c_reads;
	this->writes = c_writes;
	this->identify_cmds = c_ident;
	this->init_params_cmds = c_initp;
	this->read_cmds = c_rcmds;
	this->write_cmds = c_wcmds;
	this->bad_cmds = c_bad;
	this->aborts = c_aborts;
	this->sectors_read = c_sread;
	this->sectors_written = c_swrite;
	this->backend_errors = c_berr;
	this->command_seq = c_cseq;
	this->first_identify_seq = c_fident;
	this->first_init_params_seq = c_finitp;
	this->first_read_seq = c_fread;
	this->slave_selects = c_ssel;
	this->slave_commands = c_scmd;
	this->irq_raises = c_irq_r;
	this->irq_lowers = c_irq_l;
	this->set_features_cmds = c_sf;
	this->set_features_ok = c_sf_ok;
	this->identify_packet_cmds = c_idpkt;
	this->packet_cmds = c_pkt;
	this->timing_reads = c_trd;
	this->timing_writes = c_twr;
	this->present_slave_commands = c_ps_cmd;
	this->present_slave_identify_cmds = c_ps_id;
	this->present_slave_init_params_cmds = c_ps_ip;
	this->present_slave_read_cmds = c_ps_rc;
	this->present_slave_write_cmds = c_ps_wc;
	this->present_slave_sectors_read = c_ps_sr;
	this->present_slave_sectors_written = c_ps_sw;
	this->removable_status_cmds = c_rem_st;
	this->removable_eject_cmds = c_rem_ej;
	this->removable_eject_ok = c_rem_ej_ok;
	this->removable_lock_cmds = c_rem_lk;
	this->removable_unlock_cmds = c_rem_ul;
	this->irq_reselect_raises = c_irq_resel;
	this->irq_deselect_parks = c_irq_desel;
	this->pm_cmds = c_pm_cmd;
	this->pm_wakes = c_pm_wake;
	this->pm_sleep_aborts = c_pm_sab;
	this->pm_device_resets = c_pm_dr;
	this->pkt_xfer_mode_ok = c_pkt_xm;
	this->atapi_dma_not_ready = c_atapi_dnr;
	this->batch_read_syscalls = c_brs;
	this->batch_write_syscalls = c_bws;
	this->read_dma_cmds = c_rdma;
	this->write_dma_cmds = c_wdma;
	this->dma_sectors_read = c_dsr;
	this->dma_sectors_written = c_dsw;
	this->disk_dma_not_ready = c_ddnr;
	this->disk_dma_aborts = c_dab;
	this->flush_cmds = 0;
	return true;
}
