/*
 *  dev_display.h - NewSheep native display control BAR (issue #336).
 *
 *  BAR0 remains the stable, prefetchable scanout aperture. BAR1 is a bounded
 *  4 KiB control plane whose version-1 ABI contains only the state needed for
 *  a display-owned vertical-blank interrupt:
 *
 *    0x00 MAGIC       RO  "NSDP"
 *    0x04 VERSION     RO  major:minor (16:16)
 *    0x08 CAPS        RO  capability bitmap
 *    0x0c CONTROL     RW  bit 0: enable VBL production
 *    0x10 IRQ_STATUS  RO  bit 0: VBL pending
 *    0x14 IRQ_MASK    RW  bit 0: route pending VBL to INTA
 *    0x18 IRQ_ACK     WO  W1C pending bits
 *
 *  All registers use the architectural big-endian PowerPC value presented by
 *  the MMIO bus. A VBL remains pending while masked, multiple ticks coalesce,
 *  and INTA is held level until the guest acknowledges or masks it.
 *
 *  The remaining page is reserved. Future 2D/3D work must negotiate a newer
 *  version/capability before adding queue, fence, fault, or reset state; it
 *  must not reinterpret BAR0 or the version-1 interrupt bits.
 */

#ifndef DEV_DISPLAY_H
#define DEV_DISPLAY_H

#include <stdint.h>

#define NS_DISPLAY_BAR1_BASE 0x82000000u
#define NS_DISPLAY_BAR1_SIZE 0x00001000u

#define NS_DISPLAY_MAGIC   0x4e534450u /* "NSDP" */
#define NS_DISPLAY_VERSION 0x00010000u /* 1.0 */

enum {
	NS_DISPLAY_REG_MAGIC      = 0x00,
	NS_DISPLAY_REG_VERSION    = 0x04,
	NS_DISPLAY_REG_CAPS       = 0x08,
	NS_DISPLAY_REG_CONTROL    = 0x0c,
	NS_DISPLAY_REG_IRQ_STATUS = 0x10,
	NS_DISPLAY_REG_IRQ_MASK   = 0x14,
	NS_DISPLAY_REG_IRQ_ACK    = 0x18,
};

#define NS_DISPLAY_CAP_VBL_IRQ    0x00000001u
#define NS_DISPLAY_CONTROL_ENABLE 0x00000001u
#define NS_DISPLAY_IRQ_VBL        0x00000001u

typedef void (*NSDisplayIRQOutputFn)(void *opaque, bool asserted);

class DeviceStateWriter;
class DeviceStateReader;

struct NSDisplayDevice {
	uint32_t base;
	uint32_t control;
	uint32_t irq_status;
	uint32_t irq_mask;
	bool irq_asserted;
	bool initialized;

	NSDisplayIRQOutputFn irq_fn;
	void *irq_opaque;

	uint64_t reads;
	uint64_t writes;
	uint64_t invalid_accesses;
	uint64_t vbl_ticks;
	uint64_t vbl_latches;
	uint64_t irq_assertions;
	uint64_t irq_deassertions;

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r);
};

/* First construction clears the complete object and installs no callback. */
extern void NSDisplayInit(NSDisplayDevice *d);
/* Guest reset preserves an initialized device's IRQ binding. */
extern void NSDisplayReset(NSDisplayDevice *d);
/* Teardown withdraws the line and mutable state but preserves telemetry. */
extern void NSDisplayQuiesce(NSDisplayDevice *d);
extern void NSDisplayBindIRQOutput(NSDisplayDevice *d,
                                   NSDisplayIRQOutputFn fn, void *opaque);
extern void NSDisplayVBLTick(NSDisplayDevice *d);
extern bool NSDisplayIRQAsserted(const NSDisplayDevice *d);

/* MMIODevice callbacks. Only aligned 32-bit accesses are valid in version 1. */
extern uint64_t NSDisplayRead(void *opaque, uint32_t addr, unsigned size);
extern void NSDisplayWrite(void *opaque, uint32_t addr, unsigned size,
                           uint64_t value);

#endif /* DEV_DISPLAY_H */
