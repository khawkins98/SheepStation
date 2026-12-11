/*
 *  dev_display.cpp - NewSheep native display control BAR (issue #336).
 */

#include "dev_display.h"
#include "device_state_codec.h"

#include <string.h>

static void update_irq(NSDisplayDevice *d)
{
	const bool asserted =
	    (d->irq_status & d->irq_mask & NS_DISPLAY_IRQ_VBL) != 0;
	if (d->irq_asserted == asserted)
		return;

	d->irq_asserted = asserted;
	if (asserted)
		d->irq_assertions++;
	else
		d->irq_deassertions++;

	if (d->irq_fn != NULL)
		d->irq_fn(d->irq_opaque, asserted);
}

void NSDisplayInit(NSDisplayDevice *d)
{
	if (d == NULL)
		return;

	memset(d, 0, sizeof(*d));
	d->base = NS_DISPLAY_BAR1_BASE;
	d->initialized = true;
}

void NSDisplayReset(NSDisplayDevice *d)
{
	if (d == NULL || !d->initialized)
		return;

	const NSDisplayIRQOutputFn irq_fn = d->irq_fn;
	void *const irq_opaque = d->irq_opaque;
	const bool was_asserted = d->irq_asserted;

	memset(d, 0, sizeof(*d));
	d->base = NS_DISPLAY_BAR1_BASE;
	d->initialized = true;
	d->irq_fn = irq_fn;
	d->irq_opaque = irq_opaque;

	/* The callback observes reset state, never the stale pending latch. */
	if (was_asserted && irq_fn != NULL)
		irq_fn(irq_opaque, false);
}

void NSDisplayQuiesce(NSDisplayDevice *d)
{
	if (d == NULL || !d->initialized)
		return;

	d->control = 0;
	d->irq_status = 0;
	d->irq_mask = 0;
	update_irq(d);
}

void NSDisplayBindIRQOutput(NSDisplayDevice *d,
                            NSDisplayIRQOutputFn fn, void *opaque)
{
	if (d == NULL || !d->initialized)
		return;
	d->irq_fn = fn;
	d->irq_opaque = opaque;
}

void NSDisplayVBLTick(NSDisplayDevice *d)
{
	if (d == NULL || !d->initialized)
		return;

	d->vbl_ticks++;
	if ((d->control & NS_DISPLAY_CONTROL_ENABLE) == 0)
		return;

	if ((d->irq_status & NS_DISPLAY_IRQ_VBL) == 0) {
		d->irq_status |= NS_DISPLAY_IRQ_VBL;
		d->vbl_latches++;
	}
	update_irq(d);
}

bool NSDisplayIRQAsserted(const NSDisplayDevice *d)
{
	return d != NULL && d->initialized && d->irq_asserted;
}

static bool valid_access(NSDisplayDevice *d, uint32_t addr, unsigned size,
                         uint32_t *offset)
{
	if (addr < d->base || size != 4 || (addr & 3u) != 0 ||
	    addr - d->base >= NS_DISPLAY_BAR1_SIZE) {
		d->invalid_accesses++;
		return false;
	}

	*offset = addr - d->base;
	return true;
}

uint64_t NSDisplayRead(void *opaque, uint32_t addr, unsigned size)
{
	NSDisplayDevice *d = (NSDisplayDevice *)opaque;
	if (d == NULL)
		return 0xffffffffu;

	d->reads++;
	if (!d->initialized) {
		d->invalid_accesses++;
		return 0xffffffffu;
	}
	uint32_t offset;
	if (!valid_access(d, addr, size, &offset))
		return 0xffffffffu;

	switch (offset) {
	case NS_DISPLAY_REG_MAGIC:
		return NS_DISPLAY_MAGIC;
	case NS_DISPLAY_REG_VERSION:
		return NS_DISPLAY_VERSION;
	case NS_DISPLAY_REG_CAPS:
		return NS_DISPLAY_CAP_VBL_IRQ;
	case NS_DISPLAY_REG_CONTROL:
		return d->control;
	case NS_DISPLAY_REG_IRQ_STATUS:
		return d->irq_status;
	case NS_DISPLAY_REG_IRQ_MASK:
		return d->irq_mask;
	case NS_DISPLAY_REG_IRQ_ACK:
		return 0;
	default:
		d->invalid_accesses++;
		return 0xffffffffu;
	}
}

void NSDisplayWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	NSDisplayDevice *d = (NSDisplayDevice *)opaque;
	if (d == NULL)
		return;

	d->writes++;
	if (!d->initialized) {
		d->invalid_accesses++;
		return;
	}
	uint32_t offset;
	if (!valid_access(d, addr, size, &offset))
		return;

	const uint32_t v = (uint32_t)value;
	switch (offset) {
	case NS_DISPLAY_REG_CONTROL:
		d->control = v & NS_DISPLAY_CONTROL_ENABLE;
		break;
	case NS_DISPLAY_REG_IRQ_MASK:
		d->irq_mask = v & NS_DISPLAY_IRQ_VBL;
		update_irq(d);
		break;
	case NS_DISPLAY_REG_IRQ_ACK:
		d->irq_status &= ~(v & NS_DISPLAY_IRQ_VBL);
		update_irq(d);
		break;
	default:
		d->invalid_accesses++;
		break;
	}
}

static const uint32_t kNsDisplayStateTag = 0x50534944u; /* "DISP" */
static const uint16_t kNsDisplayStateVersion = 1u;

bool NSDisplayDevice::SaveState(DeviceStateWriter &w) const
{
	if (!w.BeginBlock(kNsDisplayStateTag, kNsDisplayStateVersion))
		return false;
	if (!w.WriteU32(this->base) ||
	    !w.WriteU32(this->control) ||
	    !w.WriteU32(this->irq_status) ||
	    !w.WriteU32(this->irq_mask) ||
	    !w.WriteBool(this->irq_asserted) ||
	    !w.WriteBool(this->initialized) ||
	    !w.WriteU64(this->reads) ||
	    !w.WriteU64(this->writes) ||
	    !w.WriteU64(this->invalid_accesses) ||
	    !w.WriteU64(this->vbl_ticks) ||
	    !w.WriteU64(this->vbl_latches) ||
	    !w.WriteU64(this->irq_assertions) ||
	    !w.WriteU64(this->irq_deassertions))
		return false;
	return w.EndBlock();
}

bool NSDisplayDevice::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kNsDisplayStateTag, kNsDisplayStateVersion, &sub))
		return false;

	NSDisplayDevice tmp;
	memset(&tmp, 0, sizeof(tmp));
	if (!sub.ReadU32(&tmp.base) ||
	    !sub.ReadU32(&tmp.control) ||
	    !sub.ReadU32(&tmp.irq_status) ||
	    !sub.ReadU32(&tmp.irq_mask) ||
	    !sub.ReadBool(&tmp.irq_asserted) ||
	    !sub.ReadBool(&tmp.initialized) ||
	    !sub.ReadU64(&tmp.reads) ||
	    !sub.ReadU64(&tmp.writes) ||
	    !sub.ReadU64(&tmp.invalid_accesses) ||
	    !sub.ReadU64(&tmp.vbl_ticks) ||
	    !sub.ReadU64(&tmp.vbl_latches) ||
	    !sub.ReadU64(&tmp.irq_assertions) ||
	    !sub.ReadU64(&tmp.irq_deassertions) ||
	    !sub.ExpectEOF())
		return false;

	tmp.irq_fn = this->irq_fn;
	tmp.irq_opaque = this->irq_opaque;
	*this = tmp;
	return true;
}
