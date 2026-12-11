/*
 *  dev_scc8530.cpp - Zilog SCC 8530 model, M1 scope (SPIKE-S3 §4.1; CORE99 §4 fence).
 *  Reachable from the Mach handler thread: no malloc/stdio (bus holds the lock).
 */

#include "dev_scc8530.h"
#include "device_state_codec.h"
#include <string.h>

void SCCReset(SCC8530 *s, uint32_t base)
{
	memset(s, 0, sizeof(*s));
	s->base = base;
}

static int decode_ch(uint32_t off, bool *is_data)
{
	// +0 B ctrl, +2 A ctrl, +4 B data, +6 A data (legacy/compat layout)
	*is_data = (off & 4) != 0;
	return (off & 2) ? SCC_CH_A : SCC_CH_B;
}

// --- Wave-2 W2-3 (rev 2 F4): the interrupt-condition state machine -----------
// Predicate + seam contract in the header. No malloc/stdio (bus-lock paths).

bool SCCIRQCondition(const SCC8530 *s, int ch)
{
	return s->rx_count[ch] > 0 &&
	       (s->wr[ch][1] & 0x18) != 0 &&     // WR1 Rx-int mode != 00 (disabled)
	       (s->wr9_shared & 0x08) != 0;      // WR9 MIE (chip-wide copy)
}

// Recompute both channels; fire the seam on TRANSITIONS only (assert AND
// deassert edges). Called at the end of every mutating entry point
// (enqueue / drain / WR1 / WR9 / reset commands).
static void scc_update_irq(SCC8530 *s)
{
	for (int ch = 0; ch < 2; ch++) {
		uint8_t cond = SCCIRQCondition(s, ch) ? 1 : 0;
		if (cond == s->irq_cond[ch])
			continue;
		s->irq_cond[ch] = cond;
		if (cond) s->irq_raises[ch]++;
		else      s->irq_lowers[ch]++;
		if (s->irq_fn)
			s->irq_fn(s->irq_opaque, ch, cond != 0);
	}
}

void SCCBindIRQOutput(SCC8530 *s,
                      void (*fn)(void *opaque, int ch, bool asserted),
                      void *opaque)
{
	s->irq_fn = fn;
	s->irq_opaque = opaque;
}

void SCCInjectRx(SCC8530 *s, int ch, uint8_t byte)
{
	// Caller holds the MMIOBus region lock.  No malloc, no stdio.
	if (s->rx_count[ch] >= SCC_RX_QUEUE_MAX) {
		s->rx_dropped++;
		return;
	}
	uint8_t tail = (s->rx_head[ch] + s->rx_count[ch]) % SCC_RX_QUEUE_MAX;
	s->rx_queue[ch][tail] = byte;
	s->rx_count[ch]++;
	s->rx_injected++;
	scc_update_irq(s);     // F4: enqueue can assert the Rx condition
}

static uint8_t read_rr(SCC8530 *s, int ch, uint8_t rr)
{
	switch (rr) {
	case 0:  return 0x04 | (s->rx_count[ch] > 0 ? 0x01 : 0x00);
	                               // bit2 Tx Buffer Empty=1; bit0 Rx avail = queue non-empty
	case 1:  return 0x01;          // bit0 All Sent=1; bits4-6 errors=0
	default: return s->wr[ch][rr & 15];    // stored state read-back (fence: nothing else probed)
	}
}

uint64_t SCCRead(void *opaque, uint32_t addr, unsigned size)
{
	SCC8530 *s = (SCC8530 *)opaque;
	(void)size;   // consumers are byte-wide; wider reads replicate the byte in the low bits
	bool is_data; int ch = decode_ch(addr - s->base, &is_data);
	if (is_data) {
		// Pop from Rx queue if available; return 0 if empty (same as before).
		if (s->rx_count[ch] > 0) {
			uint8_t v = s->rx_queue[ch][s->rx_head[ch]];
			s->rx_head[ch] = (s->rx_head[ch] + 1) % SCC_RX_QUEUE_MAX;
			s->rx_count[ch]--;
			s->rx_consumed++;
			scc_update_irq(s);     // F4: draining the last byte deasserts
			return v;
		}
		return 0;
	}
	uint8_t ptr = s->reg_ptr[ch];
	s->reg_ptr[ch] = 0;                    // any control access resets the pointer
	if (ptr == 0) s->rr0_polls++;
	return read_rr(s, ch, ptr);
}

void SCCWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	SCC8530 *s = (SCC8530 *)opaque;
	(void)size;
	uint8_t v = (uint8_t)value;
	bool is_data; int ch = decode_ch(addr - s->base, &is_data);
	if (is_data) { s->tx_bytes++; return; } // Tx sink
	uint8_t ptr = s->reg_ptr[ch];
	if (ptr == 0) {
		// WR0: low 4 bits select the register (raw 8-15 values fold the point-high
		// command in, exactly as the ROM writes them); bits 5-3 = command.
		uint8_t cmd = (v >> 3) & 7;
		if (cmd == 6) { /* 0x30 Error Reset: no latched errors to clear in M1 */ }
		s->reg_ptr[ch] = v & 0x0F;
		return;
	}
	s->reg_ptr[ch] = 0;
	s->wr[ch][ptr] = v;
	s->wr_writes++;
	if (ptr == 9) {
		// F4: WR9 is chip-wide on real silicon — track the shared copy the
		// interrupt predicate consults (per-channel storage stays for
		// read-back compat; see the header note).
		s->wr9_shared = v;
		if ((v & 0xC0) == 0xC0) {          // force hardware reset
			memset(s->wr, 0, sizeof(s->wr));
			s->reg_ptr[0] = s->reg_ptr[1] = 0;
			s->wr9_shared = 0;             // hw reset clears MIE too
		} else if ((v & 0xC0) == 0x80) {   // channel A reset
			memset(s->wr[SCC_CH_A], 0, sizeof(s->wr[SCC_CH_A]));
		} else if ((v & 0xC0) == 0x40) {   // channel B reset
			memset(s->wr[SCC_CH_B], 0, sizeof(s->wr[SCC_CH_B]));
		}
	}
	if (ptr == 1 || ptr == 9)
		scc_update_irq(s);                 // F4: enable-writes assert/deassert
}

bool SCCReadIsIdle(void *opaque, uint32_t addr, uint64_t value)
{
	SCC8530 *s = (SCC8530 *)opaque;
	uint32_t off = addr - s->base;
	// Idle = a control-port read that reported "no Rx character" (RR0 bit0 == 0).
	return (off & 4) == 0 && (value & 0x01) == 0;
}

static const uint32_t kSccStateTag = 0x30434353u; /* "SCC0" */
static const uint16_t kSccStateVersion = 1u;

bool SCC8530::SaveState(DeviceStateWriter &w) const
{
	if (!w.BeginBlock(kSccStateTag, kSccStateVersion))
		return false;
	if (!w.WriteU32(this->base) ||
	    !w.WriteBytes(this->wr, sizeof(this->wr)) ||
	    !w.WriteBytes(this->reg_ptr, sizeof(this->reg_ptr)) ||
	    !w.WriteBytes(this->rx_queue, sizeof(this->rx_queue)) ||
	    !w.WriteBytes(this->rx_head, sizeof(this->rx_head)) ||
	    !w.WriteBytes(this->rx_count, sizeof(this->rx_count)) ||
	    !w.WriteU8(this->wr9_shared) ||
	    !w.WriteBytes(this->irq_cond, sizeof(this->irq_cond)) ||
	    !w.WriteU64(this->wr_writes) ||
	    !w.WriteU64(this->tx_bytes) ||
	    !w.WriteU64(this->rr0_polls) ||
	    !w.WriteU64(this->rx_injected) ||
	    !w.WriteU64(this->rx_consumed) ||
	    !w.WriteU64(this->rx_dropped) ||
	    !w.WriteU64(this->irq_raises[0]) ||
	    !w.WriteU64(this->irq_raises[1]) ||
	    !w.WriteU64(this->irq_lowers[0]) ||
	    !w.WriteU64(this->irq_lowers[1]))
		return false;
	return w.EndBlock();
}

bool SCC8530::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kSccStateTag, kSccStateVersion, &sub))
		return false;

	SCC8530 tmp;
	memset(&tmp, 0, sizeof(tmp));
	if (!sub.ReadU32(&tmp.base) ||
	    !sub.ReadBytes(tmp.wr, sizeof(tmp.wr)) ||
	    !sub.ReadBytes(tmp.reg_ptr, sizeof(tmp.reg_ptr)) ||
	    !sub.ReadBytes(tmp.rx_queue, sizeof(tmp.rx_queue)) ||
	    !sub.ReadBytes(tmp.rx_head, sizeof(tmp.rx_head)) ||
	    !sub.ReadBytes(tmp.rx_count, sizeof(tmp.rx_count)) ||
	    !sub.ReadU8(&tmp.wr9_shared) ||
	    !sub.ReadBytes(tmp.irq_cond, sizeof(tmp.irq_cond)) ||
	    !sub.ReadU64(&tmp.wr_writes) ||
	    !sub.ReadU64(&tmp.tx_bytes) ||
	    !sub.ReadU64(&tmp.rr0_polls) ||
	    !sub.ReadU64(&tmp.rx_injected) ||
	    !sub.ReadU64(&tmp.rx_consumed) ||
	    !sub.ReadU64(&tmp.rx_dropped) ||
	    !sub.ReadU64(&tmp.irq_raises[0]) ||
	    !sub.ReadU64(&tmp.irq_raises[1]) ||
	    !sub.ReadU64(&tmp.irq_lowers[0]) ||
	    !sub.ReadU64(&tmp.irq_lowers[1]) ||
	    !sub.ExpectEOF())
		return false;

	for (int ch = 0; ch < 2; ++ch) {
		if (tmp.reg_ptr[ch] >= 16u ||
		    tmp.rx_head[ch] >= SCC_RX_QUEUE_MAX ||
		    tmp.rx_count[ch] > SCC_RX_QUEUE_MAX ||
		    tmp.irq_cond[ch] > 1u)
			return false;
	}

	/* Preserve wired host callbacks across restore. */
	tmp.irq_fn = this->irq_fn;
	tmp.irq_opaque = this->irq_opaque;
	*this = tmp;
	return true;
}
