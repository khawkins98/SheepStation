/*
 *  dev_keylargo_gpio.cpp - KeyLargo GPIO bank for extint-gpio1 (PMU interrupt)
 */

#include "dev_keylargo_gpio.h"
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

uint64_t KeyLargoGPIORead(void *opaque, uint32_t addr, unsigned size)
{
	KeyLargoGPIO *g = (KeyLargoGPIO *)opaque;
	(void)size;
	if (!g || addr < g->base)
		return 0;
	const uint32_t off = addr - g->base;
	if (off < 8u)
		return g->levels[off];
	if (off - 8u < 36u)
		return g->gpio_regs[off - 8u];
	return 0;
}

void KeyLargoGPIOWrite(void *opaque, uint32_t addr, unsigned size, uint64_t value)
{
	KeyLargoGPIO *g = (KeyLargoGPIO *)opaque;
	(void)size;
	if (!g || addr < g->base)
		return;
	const uint32_t off = addr - g->base;
	if (off < 8u)
		return;
	const uint32_t idx = off - 8u;
	if (idx >= 36u)
		return;

	uint8_t b = (uint8_t)(value & ~KEYLARGO_GPIO_IN_DATA);
	uint8_t ibit = 0;
	if (b & KEYLARGO_GPIO_OUT_ENABLE)
		ibit = (uint8_t)((b & KEYLARGO_GPIO_OUT_DATA) << 1);
	else
		ibit = g->gpio_regs[idx] & KEYLARGO_GPIO_IN_DATA;
	g->gpio_regs[idx] = (uint8_t)(b | ibit);
}
