/*
 *  dev_keylargo_gpio.cpp - KeyLargo GPIO bank for extint-gpio1 (PMU interrupt)
 *
 *  Register reads and writes are adapted from QEMU hw/misc/macio/gpio.c (MIT, Benjamin
 *  Herrenschmidt and Mark Cave-Ayland; notice in the top-level COPYRIGHT file).
 */

#include "dev_keylargo_gpio.h"
#include "device_state_codec.h"
#include <string.h>

void KeyLargoGPIOReset(KeyLargoGPIO *g, uint32_t base)
{
	if (!g)
		return;
	memset(g, 0, sizeof(*g));
	g->base = base;
	/* Idle active-LOW lines read IN_DATA=1 (high). */
	for (unsigned i = 0; i < 36; ++i)
		g->gpio_regs[i] = KEYLARGO_GPIO_IN_DATA;
	g->extint1_asserted = false;
}

void KeyLargoGPIOBindIRQOutput(KeyLargoGPIO *g,
                               void (*fn)(void *opaque, bool asserted),
                               void *opaque)
{
	if (!g)
		return;
	g->irq_fn = fn;
	g->irq_opaque = opaque;
}

void KeyLargoGPIOSetExtInt1(KeyLargoGPIO *g, bool asserted)
{
	if (!g)
		return;
	/* extint-gpio1 is GPIO index 1 (offset 0x09 = 8 + 1 from 0xF3000050). */
	if (asserted)
		g->gpio_regs[1] &= (uint8_t)~KEYLARGO_GPIO_IN_DATA;
	else
		g->gpio_regs[1] |= KEYLARGO_GPIO_IN_DATA;

	if (g->extint1_asserted == asserted)
		return;
	g->extint1_asserted = asserted;
	if (g->irq_fn)
		g->irq_fn(g->irq_opaque, asserted);
}

static uint8_t read_gpio_byte(const KeyLargoGPIO *g, uint32_t off)
{
	if (off < 8u)
		return g->levels[off];
	if (off - 8u < 36u)
		return g->gpio_regs[off - 8u];
	return 0;
}

static void write_gpio_byte(KeyLargoGPIO *g, uint32_t off, uint8_t val)
{
	if (off < 8u)
		return;
	const uint32_t idx = off - 8u;
	if (idx >= 36u)
		return;

	uint8_t b = (uint8_t)(val & ~KEYLARGO_GPIO_IN_DATA);
	uint8_t ibit = 0;
	if (b & KEYLARGO_GPIO_OUT_ENABLE)
		ibit = (uint8_t)((b & KEYLARGO_GPIO_OUT_DATA) << 1);
	else
		ibit = g->gpio_regs[idx] & KEYLARGO_GPIO_IN_DATA;
	g->gpio_regs[idx] = (uint8_t)(b | ibit);
}

uint64_t KeyLargoGPIORead(void *opaque, uint32_t addr, unsigned size)
{
	KeyLargoGPIO *g = (KeyLargoGPIO *)opaque;
	if (!g || addr < g->base || size == 0u || size > 8u)
		return 0;
	const uint32_t off = addr - g->base;
	if (size == 1u)
		return read_gpio_byte(g, off);
	uint64_t v = 0;
	for (unsigned i = 0; i < size; ++i) {
		const uint64_t byte_off = (uint64_t)off + i;
		const uint8_t b = (byte_off < 44u) ? read_gpio_byte(g, (uint32_t)byte_off) : 0u;
		v = (v << 8) | b;
	}
	return v;
}

void KeyLargoGPIOWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	KeyLargoGPIO *g = (KeyLargoGPIO *)opaque;
	if (!g || addr < g->base || size == 0u || size > 8u)
		return;
	const uint32_t off = addr - g->base;
	if (size == 1u) {
		write_gpio_byte(g, off, (uint8_t)value);
		return;
	}
	for (unsigned i = 0; i < size; ++i) {
		const uint64_t byte_off = (uint64_t)off + i;
		if (byte_off < 44u) {
			const unsigned shift = (size - 1u - i) * 8u;
			write_gpio_byte(g, (uint32_t)byte_off, (uint8_t)((value >> shift) & 0xffu));
		}
	}
}

static const uint32_t kKeyLargoGpioStateTag = 0x4F495047u; /* "GPIO" */
static const uint16_t kKeyLargoGpioStateVersion = 1u;

bool KeyLargoGPIO::SaveState(DeviceStateWriter &w) const
{
	if (!w.BeginBlock(kKeyLargoGpioStateTag, kKeyLargoGpioStateVersion))
		return false;
	if (!w.WriteU32(this->base) ||
	    !w.WriteBytes(this->levels, sizeof(this->levels)) ||
	    !w.WriteBytes(this->gpio_regs, sizeof(this->gpio_regs)) ||
	    !w.WriteBool(this->extint1_asserted))
		return false;
	return w.EndBlock();
}

bool KeyLargoGPIO::LoadState(DeviceStateReader &r)
{
	DeviceStateReader sub;
	if (!r.ReadBlock(kKeyLargoGpioStateTag, kKeyLargoGpioStateVersion, &sub))
		return false;

	KeyLargoGPIO tmp;
	memset(&tmp, 0, sizeof(tmp));
	if (!sub.ReadU32(&tmp.base) ||
	    !sub.ReadBytes(tmp.levels, sizeof(tmp.levels)) ||
	    !sub.ReadBytes(tmp.gpio_regs, sizeof(tmp.gpio_regs)) ||
	    !sub.ReadBool(&tmp.extint1_asserted) ||
	    !sub.ExpectEOF())
		return false;

	tmp.irq_fn = this->irq_fn;
	tmp.irq_opaque = this->irq_opaque;
	*this = tmp;
	return true;
}
