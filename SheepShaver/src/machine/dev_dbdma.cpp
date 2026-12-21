/*
 *  dev_dbdma.cpp - Apple DBDMA channel register model.
 *
 *  The control/status logic is adapted from QEMU hw/misc/macio/mac_dbdma.c (MIT; authors
 *  and notice in the top-level COPYRIGHT file).  The descriptor executor is our own.
 */

#include "dev_dbdma.h"
#include "device_state_codec.h"

#include <stdio.h>
#include <string.h>

static inline uint32_t host_to_guest_le32(uint32_t v)
{
	return __builtin_bswap32(v);
}

static inline uint32_t guest_to_host_le32(uint32_t v)
{
	return __builtin_bswap32(v);
}

static void dbdma_warn(DbdmaChannel *d, const char *what)
{
	d->unsupported++;
	if (!d->warn_what)
		d->warn_what = what;
}

static uint16_t read_le16(const uint8_t *p)
{
	return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static void write_le16(uint8_t *p, uint16_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
}

int DbdmaReadGuest(DbdmaChannel *d, uint32_t guest_addr, void *buf, size_t len)
{
	return d->memory ? d->memory(d->memory_opaque, guest_addr, buf, len, 0) : -1;
}

int DbdmaWriteGuest(DbdmaChannel *d, uint32_t guest_addr, const void *buf, size_t len)
{
	return d->memory ? d->memory(d->memory_opaque, guest_addr, (void *)buf, len, 1) : -1;
}

static void dbdma_raise_irq(DbdmaChannel *d)
{
	d->irqs++;
	if (d->irq)
		d->irq(d->irq_opaque);
}

// QEMU kill_channel(): DEAD set, ACTIVE cleared, interrupt raised. RUN is left
// to software, which clears DEAD by writing RUN 1->0 (dbdma_control_write).
static void dbdma_kill(DbdmaChannel *d, const char *what)
{
	d->transfer_failures++;
	dbdma_warn(d, what);
	d->regs[DBDMA_REG_STATUS >> 2] |= DBDMA_DEAD;
	d->regs[DBDMA_REG_STATUS >> 2] &= ~DBDMA_ACTIVE;
	d->waiting = 0;
	dbdma_raise_irq(d);
}

// Apple DBDMA condition: (DEVSTAT & mask) == (value & mask), mask in bits
// 16-23 of the select register and value in bits 0-7 (S7..S0).
static bool dbdma_condition(const DbdmaChannel *d, uint32_t sel_off, unsigned field)
{
	if (field == DBDMA_COND_NEVER)
		return false;
	if (field == DBDMA_COND_ALWAYS)
		return true;
	const uint32_t sel = d->regs[sel_off >> 2];
	const uint32_t status = d->regs[DBDMA_REG_STATUS >> 2] & DBDMA_DEVSTAT;
	const uint32_t mask = (sel >> 16) & DBDMA_DEVSTAT;
	const bool cond = (status & mask) == (sel & DBDMA_DEVSTAT & mask);
	return field == DBDMA_COND_IFSET ? cond : !cond;
}

// Completion tail shared by INPUT/OUTPUT and NOP (QEMU dbdma_end()/nop()):
// write back xfer_status (and res_count for transfers), then the interrupt
// condition, then branch-or-next. Returns false if the write-back failed.
static bool dbdma_complete(DbdmaChannel *d, uint32_t ptr, uint8_t *descriptor,
                           uint16_t command, bool transfer, uint16_t residual)
{
	if (transfer)
		write_le16(descriptor + 12, residual);
	write_le16(descriptor + 14, (uint16_t)d->regs[DBDMA_REG_STATUS >> 2]);
	if (DbdmaWriteGuest(d, ptr, descriptor, DBDMA_DESCRIPTOR_SIZE)) {
		dbdma_kill(d, "dbdma: descriptor completion write failed");
		return false;
	}
	d->descriptor_completions++;
	if (dbdma_condition(d, DBDMA_REG_INTR_SEL, (command & DBDMA_INTR_MASK) >> 4))
		dbdma_raise_irq(d);
	if (dbdma_condition(d, DBDMA_REG_BRANCH_SEL, (command & DBDMA_BR_MASK) >> 2)) {
		d->branches++;
		d->regs[DBDMA_REG_CMDPTR_LO >> 2] = read_le32(descriptor + 8) & ~0x0fu;
		d->regs[DBDMA_REG_STATUS >> 2] |= DBDMA_BT;
	} else {
		d->regs[DBDMA_REG_CMDPTR_LO >> 2] = ptr + DBDMA_DESCRIPTOR_SIZE;
		d->regs[DBDMA_REG_STATUS >> 2] &= ~DBDMA_BT;
	}
	return true;
}

static void dbdma_execute(DbdmaChannel *d)
{
	// A channel remains register-only until a device explicitly binds both ends.
	if (!d->memory || !d->transfer || d->executing)
		return;
	d->executing = 1;

	for (unsigned count = 0; count < DBDMA_MAX_DESCRIPTORS_PER_RUN; count++) {
		const uint32_t status = d->regs[DBDMA_REG_STATUS >> 2];
		if ((status & (DBDMA_RUN | DBDMA_ACTIVE)) != (DBDMA_RUN | DBDMA_ACTIVE) ||
		    (status & (DBDMA_PAUSE | DBDMA_DEAD))) {
			d->executing = 0;
			return;
		}
		uint8_t descriptor[DBDMA_DESCRIPTOR_SIZE];
		const uint32_t ptr = d->regs[DBDMA_REG_CMDPTR_LO >> 2];
		if (DbdmaReadGuest(d, ptr, descriptor, sizeof descriptor)) {
			dbdma_kill(d, "dbdma: descriptor fetch failed");
			d->executing = 0;
			return;
		}
		d->descriptor_fetches++;
		d->regs[DBDMA_REG_STATUS >> 2] &= ~DBDMA_WAKE;   // QEMU: cleared at command fetch

		const uint16_t request = read_le16(descriptor + 0);
		const uint16_t command = read_le16(descriptor + 2);
		const uint32_t address = read_le32(descriptor + 4);
		const uint16_t operation = command & DBDMA_CMD_MASK;
		const unsigned wait_field = command & DBDMA_WAIT_MASK;

		if (operation == DBDMA_CMD_STOP) {
			// QEMU stop(): clears ACTIVE only; the command pointer stays on the
			// STOP so a later WAKE re-reads it (and a rewritten list resumes).
			d->regs[DBDMA_REG_STATUS >> 2] &= ~DBDMA_ACTIVE;
			d->executing = 0;
			return;
		}
		if (operation == DBDMA_CMD_NOP) {
			if (dbdma_condition(d, DBDMA_REG_WAIT_SEL, wait_field)) {
				d->executing = 0;
				return;   // stays ACTIVE on this NOP until WAKE re-evaluates it
			}
			if (!dbdma_complete(d, ptr, descriptor, command, false, 0)) {
				d->executing = 0;
				return;
			}
			continue;
		}
		if (operation == DBDMA_CMD_LOAD_WORD || operation == DBDMA_CMD_STORE_WORD) {
			const uint16_t key = command & DBDMA_KEY_MASK;
			if (key != DBDMA_KEY_SYSTEM) {
				dbdma_kill(d, "dbdma: load/store unsupported key");
				d->executing = 0;
				return;
			}
			const unsigned rbits = request & 7u;
			size_t len = 1u;
			uint32_t eff_addr = address;
			if (rbits & 4u) {
				len = 4u;
				eff_addr &= ~3u;
			} else if (rbits & 2u) {
				len = 2u;
				eff_addr &= ~1u;
			}
			if (!d->waiting) {
				const int io_rc = (operation == DBDMA_CMD_LOAD_WORD)
					? DbdmaReadGuest(d, eff_addr, descriptor + 8, len)
					: DbdmaWriteGuest(d, eff_addr, descriptor + 8, len);
				if (io_rc != 0) {
					dbdma_kill(d, "dbdma: load/store memory transfer failed");
					d->executing = 0;
					return;
				}
			} else if (operation == DBDMA_CMD_LOAD_WORD) {
				// Restore the bytes loaded before the WAIT stall into descriptor+8.
				const uint32_t saved = d->wait_residual;
				for (size_t i = 0; i < len; ++i)
					descriptor[8 + i] = (uint8_t)(saved >> (i * 8u));
			}
			if (dbdma_condition(d, DBDMA_REG_WAIT_SEL, wait_field)) {
				d->waiting = 1;
				d->wait_residual = (operation == DBDMA_CMD_LOAD_WORD)
					? read_le32(descriptor + 8)
					: 0u;
				d->executing = 0;
				return;
			}
			d->waiting = 0;
			d->regs[DBDMA_REG_STATUS >> 2] &= ~(DBDMA_FLUSH | DBDMA_BT);
			write_le16(descriptor + 14, (uint16_t)d->regs[DBDMA_REG_STATUS >> 2]);
			if (DbdmaWriteGuest(d, ptr, descriptor, DBDMA_DESCRIPTOR_SIZE)) {
				dbdma_kill(d, "dbdma: descriptor completion write failed");
				d->executing = 0;
				return;
			}
			d->descriptor_completions++;
			if (dbdma_condition(d, DBDMA_REG_INTR_SEL, (command & DBDMA_INTR_MASK) >> 4))
				dbdma_raise_irq(d);
			d->regs[DBDMA_REG_CMDPTR_LO >> 2] = ptr + DBDMA_DESCRIPTOR_SIZE;
			continue;
		}
		if (operation != DBDMA_CMD_OUTPUT_MORE && operation != DBDMA_CMD_OUTPUT_LAST &&
		    operation != DBDMA_CMD_INPUT_MORE && operation != DBDMA_CMD_INPUT_LAST) {
			dbdma_kill(d, "dbdma: unsupported descriptor command");
			d->executing = 0;
			return;
		}
		// QEMU start_input/start_output: KEY_REGS/KEY_DEVICE/KEY_SYSTEM and a
		// null buffer are not implemented by mac-io and kill the channel.
		if ((command & DBDMA_KEY_MASK) > DBDMA_KEY_STREAM3 || address == 0) {
			dbdma_kill(d, "dbdma: unsupported key or null buffer");
			d->executing = 0;
			return;
		}

		// Apple DBDMA reqCount is 16-bit where 0 encodes 65,536 bytes (QEMU
		// mac_dbdma.c req_count == 0 ? 0x10000 : req_count). A 65,536-byte
		// descriptor cannot report zero progress through res_count because
		// (uint16_t)65536 aliases 0 (complete); zero progress must return
		// DBDMA_XFER_NOT_READY.
		const uint32_t req_bytes = request ? (uint32_t)request : 65536u;
		uint32_t residual = req_bytes;
		const int output = operation == DBDMA_CMD_OUTPUT_MORE || operation == DBDMA_CMD_OUTPUT_LAST;
		const int is_last = operation == DBDMA_CMD_OUTPUT_LAST || operation == DBDMA_CMD_INPUT_LAST;
		if (d->waiting) {
			// The transfer already happened; only its completion was held.
			residual = d->wait_residual;
		} else {
			const int rc = d->transfer(d, d->transfer_opaque, output, address, req_bytes,
			                           is_last, &residual);
			if (rc == DBDMA_XFER_NOT_READY) {
				// No device data phase yet: stay ACTIVE on this descriptor
				// until the device kicks us (QEMU io->processing = false).
				d->not_ready++;
				d->executing = 0;
				return;
			}
			if (rc != DBDMA_XFER_OK || residual > req_bytes ||
			    (req_bytes == 65536u && residual == 65536u)) {
				dbdma_kill(d, "dbdma: stream transfer failed");
				d->executing = 0;
				return;
			}
			d->transfer_bytes += req_bytes - residual;
		}
		// QEMU dbdma_end(): a WAIT condition holds the completion (status
		// write-back, interrupt and branch) until software re-evaluates it.
		if (dbdma_condition(d, DBDMA_REG_WAIT_SEL, wait_field)) {
			d->waiting = 1;
			d->wait_residual = residual;
			d->executing = 0;
			return;
		}
		d->waiting = 0;
		if (is_last)
			d->regs[DBDMA_REG_STATUS >> 2] &= ~DBDMA_FLUSH;
		if (!dbdma_complete(d, ptr, descriptor, command, true, (uint16_t)residual)) {
			d->executing = 0;
			return;
		}
	}

	dbdma_kill(d, "dbdma: descriptor execution limit reached");
	d->executing = 0;
}

void DbdmaKick(DbdmaChannel *d)
{
	if (!d)
		return;
	d->kicks++;
	dbdma_execute(d);
}

void DbdmaBindIRQ(DbdmaChannel *d, DbdmaIRQFn irq, void *opaque)
{
	d->irq = irq;
	d->irq_opaque = opaque;
}

void DbdmaReset(DbdmaChannel *d, uint32_t base)
{
	memset(d, 0, sizeof(*d));
	d->base = base;
}

static void dbdma_control_write(DbdmaChannel *d, uint32_t control)
{
	const uint16_t mask = (uint16_t)(control >> 16);
	const uint16_t value = (uint16_t)control;
	uint32_t status = d->regs[DBDMA_REG_STATUS >> 2];

	d->control_writes++;

	if (mask & DBDMA_RUN) {
		if (value & DBDMA_RUN) {
			if (!(status & DBDMA_RUN))
				d->run_starts++;
			status |= DBDMA_RUN;
		} else {
			if (status & DBDMA_RUN)
				d->run_stops++;
			status &= ~(DBDMA_DEAD | DBDMA_RUN);
			d->waiting = 0;   // a stopped channel abandons any held completion
		}
	}

	if ((mask & DBDMA_WAKE) && (value & DBDMA_WAKE) && (status & DBDMA_RUN))
		status |= DBDMA_WAKE;

	if (mask & DBDMA_PAUSE)
		status = (status & ~DBDMA_PAUSE) | (value & DBDMA_PAUSE);

	const uint16_t devstat_mask = mask & DBDMA_DEVSTAT;
	if (devstat_mask)
		status = (status & ~devstat_mask) | (value & devstat_mask);

	// FLUSH is asserted only while the device-specific stream is being drained.
	// This register-only slice has no in-flight stream, so completion is immediate
	// and the observable settled status has FLUSH clear.
	status &= ~DBDMA_FLUSH;

	if ((status & DBDMA_PAUSE) || !(status & DBDMA_RUN))
		status &= ~DBDMA_ACTIVE;
	else if ((mask & (DBDMA_RUN | DBDMA_PAUSE)) ||
	         ((mask & DBDMA_WAKE) && (value & DBDMA_WAKE)))
		status |= DBDMA_ACTIVE;

	d->regs[DBDMA_REG_STATUS >> 2] = status;
	if ((status & (DBDMA_RUN | DBDMA_ACTIVE)) == (DBDMA_RUN | DBDMA_ACTIVE))
		dbdma_execute(d);
}

uint64_t DbdmaRead(void *opaque, uint32_t addr, unsigned size)
{
	DbdmaChannel *d = (DbdmaChannel *)opaque;
	d->reads++;
	if (size != 4 || addr < d->base || addr >= d->base + DBDMA_REGION_SPAN ||
	    ((addr - d->base) & 3u)) {
		dbdma_warn(d, "dbdma: non-32-bit or unaligned read");
		return 0xffffffffu;
	}

	const uint32_t off = addr - d->base;
	if (off >= sizeof d->regs) {
		dbdma_warn(d, "dbdma: read outside implemented register bank");
		return 0;
	}

	uint32_t value = d->regs[off >> 2];
	if (off == DBDMA_REG_CONTROL)
		value = d->regs[DBDMA_REG_STATUS >> 2];
	else if (off == DBDMA_REG_CMDPTR_HI || off == DBDMA_REG_XFER_MODE)
		value = 0; // 32-bit channel: high/extended-mode registers are unused.
	return host_to_guest_le32(value);
}

void DbdmaBindMemory(DbdmaChannel *d, DbdmaMemoryFn memory, void *opaque)
{
	d->memory = memory;
	d->memory_opaque = opaque;
}

void DbdmaBindTransfer(DbdmaChannel *d, DbdmaTransferFn transfer, void *opaque)
{
	d->transfer = transfer;
	d->transfer_opaque = opaque;
}

void DbdmaWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value64)
{
	DbdmaChannel *d = (DbdmaChannel *)opaque;
	d->writes++;
	if (size != 4 || addr < d->base || addr >= d->base + DBDMA_REGION_SPAN ||
	    ((addr - d->base) & 3u)) {
		dbdma_warn(d, "dbdma: non-32-bit or unaligned write");
		return;
	}

	const uint32_t off = addr - d->base;
	if (off >= sizeof d->regs) {
		dbdma_warn(d, "dbdma: write outside implemented register bank");
		return;
	}

	const uint32_t value = guest_to_host_le32((uint32_t)value64);
	if (off == DBDMA_REG_CONTROL) {
		d->regs[DBDMA_REG_CONTROL >> 2] = value;
		dbdma_control_write(d, value);
		return;
	}
	if (off == DBDMA_REG_CMDPTR_LO) {
		// QEMU dbdma_write: "cmdptr cannot be modified if channel is ACTIVE".
		if (d->regs[DBDMA_REG_STATUS >> 2] & DBDMA_ACTIVE)
			return;
		d->regs[off >> 2] = value & ~0x0fu;
		d->waiting = 0;
		return;
	}
	if (off == DBDMA_REG_STATUS || off == DBDMA_REG_INTR_SEL ||
	    off == DBDMA_REG_BRANCH_SEL || off == DBDMA_REG_WAIT_SEL) {
		d->regs[off >> 2] = value;
		return;
	}
	if (off == DBDMA_REG_CMDPTR_HI || off == DBDMA_REG_XFER_MODE) {
		// Defined but unused on this 32-bit KeyLargo channel.
		return;
	}

	d->regs[off >> 2] = value;
}

const char *DbdmaTakePendingWarning(DbdmaChannel *d)
{
	const char *what = d->warn_what;
	d->warn_what = NULL;
	return what;
}

size_t DbdmaFormatStats(const DbdmaChannel *d, char *buf, size_t buflen)
{
	if (!buf || !buflen)
		return 0;
	const int n = snprintf(buf, buflen,
	        "reads=%llu writes=%llu control=%llu starts=%llu stops=%llu "
	        "status=0x%04x cmdptr=0x%08x desc=%llu complete=%llu bytes=%llu failures=%llu unsupported=%llu "
	        "irqs=%llu branches=%llu not_ready=%llu kicks=%llu",
	        (unsigned long long)d->reads, (unsigned long long)d->writes,
	        (unsigned long long)d->control_writes,
	        (unsigned long long)d->run_starts, (unsigned long long)d->run_stops,
	        d->regs[DBDMA_REG_STATUS >> 2] & 0xffffu,
	        d->regs[DBDMA_REG_CMDPTR_LO >> 2],
	        (unsigned long long)d->descriptor_fetches,
	        (unsigned long long)d->descriptor_completions,
	        (unsigned long long)d->transfer_bytes,
	        (unsigned long long)d->transfer_failures,
	        (unsigned long long)d->unsupported,
	        (unsigned long long)d->irqs, (unsigned long long)d->branches,
	        (unsigned long long)d->not_ready, (unsigned long long)d->kicks);
	return n > 0 ? (size_t)n : 0;
}

bool DbdmaHasInFlightDMA(const DbdmaChannel *d)
{
	if (!d)
		return false;
	if (d->executing || d->waiting)
		return true;
	const uint32_t status = d->regs[DBDMA_REG_STATUS >> 2];
	return (status & (DBDMA_RUN | DBDMA_ACTIVE)) == (DBDMA_RUN | DBDMA_ACTIVE) &&
	       !(status & (DBDMA_PAUSE | DBDMA_DEAD));
}

static const uint32_t kDbdmaStateTag = 0x414D4244u; /* "DBMA" */
static const uint16_t kDbdmaStateVersion = 1u;

bool DbdmaChannel::SaveState(DeviceStateWriter &w) const
{
	if (!w.BeginBlock(kDbdmaStateTag, kDbdmaStateVersion))
		return false;
	if (!w.WriteU32(this->base))
		return false;
	for (int i = 0; i < 16; ++i) {
		if (!w.WriteU32(this->regs[i]))
			return false;
	}
	if (!w.WriteU8(this->executing) ||
	    !w.WriteU8(this->waiting) ||
	    !w.WriteU32(this->wait_residual) ||
	    !w.WriteU64(this->reads) ||
	    !w.WriteU64(this->writes) ||
	    !w.WriteU64(this->control_writes) ||
	    !w.WriteU64(this->run_starts) ||
	    !w.WriteU64(this->run_stops) ||
	    !w.WriteU64(this->unsupported) ||
	    !w.WriteU64(this->descriptor_fetches) ||
	    !w.WriteU64(this->descriptor_completions) ||
	    !w.WriteU64(this->transfer_bytes) ||
	    !w.WriteU64(this->transfer_failures) ||
	    !w.WriteU64(this->irqs) ||
	    !w.WriteU64(this->branches) ||
	    !w.WriteU64(this->not_ready) ||
	    !w.WriteU64(this->kicks))
		return false;
	return w.EndBlock();
}

bool DbdmaChannel::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kDbdmaStateTag, kDbdmaStateVersion, &sub))
		return false;

	DbdmaChannel tmp;
	memset(&tmp, 0, sizeof(tmp));
	if (!sub.ReadU32(&tmp.base))
		return false;
	for (int i = 0; i < 16; ++i) {
		if (!sub.ReadU32(&tmp.regs[i]))
			return false;
	}
	if (!sub.ReadU8(&tmp.executing) ||
	    !sub.ReadU8(&tmp.waiting) ||
	    !sub.ReadU32(&tmp.wait_residual) ||
	    !sub.ReadU64(&tmp.reads) ||
	    !sub.ReadU64(&tmp.writes) ||
	    !sub.ReadU64(&tmp.control_writes) ||
	    !sub.ReadU64(&tmp.run_starts) ||
	    !sub.ReadU64(&tmp.run_stops) ||
	    !sub.ReadU64(&tmp.unsupported) ||
	    !sub.ReadU64(&tmp.descriptor_fetches) ||
	    !sub.ReadU64(&tmp.descriptor_completions) ||
	    !sub.ReadU64(&tmp.transfer_bytes) ||
	    !sub.ReadU64(&tmp.transfer_failures) ||
	    !sub.ReadU64(&tmp.irqs) ||
	    !sub.ReadU64(&tmp.branches) ||
	    !sub.ReadU64(&tmp.not_ready) ||
	    !sub.ReadU64(&tmp.kicks) ||
	    !sub.ExpectEOF())
		return false;

	if (tmp.executing > 1u || tmp.waiting > 1u)
		return false;

	/* Preserve wired host callbacks across restore. */
	tmp.memory = this->memory;
	tmp.memory_opaque = this->memory_opaque;
	tmp.transfer = this->transfer;
	tmp.transfer_opaque = this->transfer_opaque;
	tmp.irq = this->irq;
	tmp.irq_opaque = this->irq_opaque;
	tmp.warn_what = NULL;

	*this = tmp;
	return true;
}
