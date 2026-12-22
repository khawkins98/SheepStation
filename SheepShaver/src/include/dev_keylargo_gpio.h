/*
 *  dev_keylargo_gpio.h - KeyLargo GPIO bank for extint-gpio1 (PMU interrupt)
 *  (Issue #10: PowerBook profile with via-pmu and battery).
 *
 *  Mapped inside KeyLargo mac-io at 0xF3000050..0xF300007F (size 0x30):
 *    - Offsets 0x00..0x07: GPIO levels (read-only)
 *    - Offsets 0x08..0x2B: gpio_regs[0..35]
 *      - gpio_regs[1] at offset 0x09 (0xF3000059) = extint-gpio1 (PMU extint,
 *        active-LOW IN_DATA bit 0x02; routes to OpenPIC IRQ 0x2F).
 *
 *  PROVENANCE: hardware register offsets and polarity from Apple KeyLargo /
 *  PowerBook6,4 OF dump; register reads and writes adapted from QEMU
 *  hw/misc/macio/gpio.c (MIT; notice in the top-level COPYRIGHT file).
 *
 *  THREADING / LOCKING (§2g):
 *    - Read/Write and KeyLargoGPIOSetExtInt1 run under the GPIO/VIA bus lock
 *      and must never allocate or touch stdio.
 *    - Lock ordering invariant: VIA/GPIO region lock -> OpenPIC region lock.
 */

#ifndef DEV_KEYLARGO_GPIO_H
#define DEV_KEYLARGO_GPIO_H

#include "mmio_bus.h"
#include <stdbool.h>
#include <stdint.h>

#define KEYLARGO_GPIO_BASE 0xF3000050u
#define KEYLARGO_GPIO_SPAN 0x00000030u

#define KEYLARGO_GPIO_OUT_DATA   0x01u
#define KEYLARGO_GPIO_IN_DATA    0x02u
#define KEYLARGO_GPIO_OUT_ENABLE 0x04u

class DeviceStateWriter;
class DeviceStateReader;

struct KeyLargoGPIO {
	uint32_t base;
	uint8_t  levels[8];
	uint8_t  gpio_regs[36];
	bool     extint1_asserted;
	void   (*irq_fn)(void *opaque, bool asserted);
	void    *irq_opaque;

	bool SaveState(DeviceStateWriter &w) const;
	bool LoadState(DeviceStateReader &r);
};

extern void KeyLargoGPIOReset(KeyLargoGPIO *g, uint32_t base);
extern void KeyLargoGPIOBindIRQOutput(KeyLargoGPIO *g,
                                      void (*fn)(void *opaque, bool asserted),
                                      void *opaque);
/* Set PMU external interrupt state (asserted = active-LOW line pulled low). */
extern void KeyLargoGPIOSetExtInt1(KeyLargoGPIO *g, bool asserted);

extern uint64_t KeyLargoGPIORead(void *opaque, uint32_t addr, unsigned size);
extern void KeyLargoGPIOWrite(void *opaque, uint32_t addr, unsigned size,
                              uint64_t value);

#endif /* DEV_KEYLARGO_GPIO_H */
