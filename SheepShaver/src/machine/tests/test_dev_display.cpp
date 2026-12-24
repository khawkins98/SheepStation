/*
 *  test_dev_display.cpp - Unit and OpenPIC composition tests for issue #336.
 */

#include "dev_display.h"
#include "dev_openpic.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static int n_pass;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

static uint32_t rd(NSDisplayDevice *d, uint32_t offset)
{
	return (uint32_t)NSDisplayRead(d, NS_DISPLAY_BAR1_BASE + offset, 4);
}

static void wr(NSDisplayDevice *d, uint32_t offset, uint32_t value)
{
	NSDisplayWrite(d, NS_DISPLAY_BAR1_BASE + offset, 4, value);
}

struct IRQRecorder {
	NSDisplayDevice *display;
	bool levels[16];
	uint32_t statuses[16];
	uint32_t masks[16];
	unsigned count;
};

static void record_irq(void *opaque, bool asserted)
{
	IRQRecorder *r = (IRQRecorder *)opaque;
	assert(r->count < 16);
	r->levels[r->count] = asserted;
	r->statuses[r->count] = r->display->irq_status;
	r->masks[r->count] = r->display->irq_mask;
	r->count++;
}

static void test_register_contract()
{
	NSDisplayDevice d;
	memset(&d, 0xa5, sizeof(d));
	NSDisplayInit(&d);

	CHECK(d.base == NS_DISPLAY_BAR1_BASE);
	CHECK(d.initialized);
	CHECK(rd(&d, NS_DISPLAY_REG_MAGIC) == NS_DISPLAY_MAGIC);
	CHECK(rd(&d, NS_DISPLAY_REG_VERSION) == NS_DISPLAY_VERSION);
	CHECK(rd(&d, NS_DISPLAY_REG_CAPS) == NS_DISPLAY_CAP_VBL_IRQ);
	CHECK(rd(&d, NS_DISPLAY_REG_CONTROL) == 0);
	CHECK(rd(&d, NS_DISPLAY_REG_IRQ_STATUS) == 0);
	CHECK(rd(&d, NS_DISPLAY_REG_IRQ_MASK) == 0);
	CHECK(rd(&d, NS_DISPLAY_REG_IRQ_ACK) == 0);

	const uint64_t invalid = d.invalid_accesses;
	CHECK(NSDisplayRead(&d, NS_DISPLAY_BAR1_BASE, 1) == 0xffffffffu);
	CHECK(NSDisplayRead(&d, NS_DISPLAY_BAR1_BASE + 2, 4) == 0xffffffffu);
	CHECK(NSDisplayRead(&d, NS_DISPLAY_BAR1_BASE - 4, 4) == 0xffffffffu);
	CHECK(NSDisplayRead(&d, NS_DISPLAY_BAR1_BASE + NS_DISPLAY_BAR1_SIZE, 4)
	      == 0xffffffffu);
	CHECK(NSDisplayRead(&d, NS_DISPLAY_BAR1_BASE + 0x1c, 4) == 0xffffffffu);
	CHECK(d.invalid_accesses == invalid + 5);

	wr(&d, NS_DISPLAY_REG_MAGIC, 0);
	wr(&d, NS_DISPLAY_REG_VERSION, 0);
	wr(&d, NS_DISPLAY_REG_CAPS, 0);
	wr(&d, NS_DISPLAY_REG_IRQ_STATUS, NS_DISPLAY_IRQ_VBL);
	CHECK(rd(&d, NS_DISPLAY_REG_MAGIC) == NS_DISPLAY_MAGIC);
	CHECK(rd(&d, NS_DISPLAY_REG_IRQ_STATUS) == 0);
	CHECK(d.invalid_accesses == invalid + 9);

	wr(&d, NS_DISPLAY_REG_CONTROL, 0xffffffffu);
	wr(&d, NS_DISPLAY_REG_IRQ_MASK, 0xffffffffu);
	CHECK(rd(&d, NS_DISPLAY_REG_CONTROL) == NS_DISPLAY_CONTROL_ENABLE);
	CHECK(rd(&d, NS_DISPLAY_REG_IRQ_MASK) == NS_DISPLAY_IRQ_VBL);
}

static void test_level_latch_and_reset()
{
	NSDisplayDevice d = {};
	NSDisplayInit(&d);
	IRQRecorder recorder = {};
	recorder.display = &d;
	NSDisplayBindIRQOutput(&d, record_irq, &recorder);

	NSDisplayVBLTick(&d);
	CHECK(d.vbl_ticks == 1 && d.vbl_latches == 0);
	CHECK(recorder.count == 0);

	wr(&d, NS_DISPLAY_REG_CONTROL, NS_DISPLAY_CONTROL_ENABLE);
	NSDisplayVBLTick(&d);
	NSDisplayVBLTick(&d);
	CHECK(d.vbl_ticks == 3 && d.vbl_latches == 1);
	CHECK(rd(&d, NS_DISPLAY_REG_IRQ_STATUS) == NS_DISPLAY_IRQ_VBL);
	CHECK(!NSDisplayIRQAsserted(&d));

	/* Unmasking remembered status asserts exactly once. */
	wr(&d, NS_DISPLAY_REG_IRQ_MASK, NS_DISPLAY_IRQ_VBL);
	CHECK(NSDisplayIRQAsserted(&d));
	CHECK(recorder.count == 1 && recorder.levels[0]);
	CHECK(recorder.statuses[0] == NS_DISPLAY_IRQ_VBL);
	CHECK(recorder.masks[0] == NS_DISPLAY_IRQ_VBL);

	/* An unrelated W1C bit cannot withdraw the owned level. */
	wr(&d, NS_DISPLAY_REG_IRQ_ACK, 0x80000000u);
	CHECK(NSDisplayIRQAsserted(&d) && recorder.count == 1);
	wr(&d, NS_DISPLAY_REG_IRQ_ACK, NS_DISPLAY_IRQ_VBL);
	CHECK(!NSDisplayIRQAsserted(&d));
	CHECK(recorder.count == 2 && !recorder.levels[1]);
	CHECK(recorder.statuses[1] == 0);

	/* A new tick reasserts; masking lowers without discarding status. */
	NSDisplayVBLTick(&d);
	wr(&d, NS_DISPLAY_REG_IRQ_MASK, 0);
	CHECK(recorder.count == 4);
	CHECK(recorder.levels[2] && !recorder.levels[3]);
	CHECK(rd(&d, NS_DISPLAY_REG_IRQ_STATUS) == NS_DISPLAY_IRQ_VBL);
	CHECK(d.irq_assertions == 2 && d.irq_deassertions == 2);

	wr(&d, NS_DISPLAY_REG_IRQ_MASK, NS_DISPLAY_IRQ_VBL);
	CHECK(NSDisplayIRQAsserted(&d));
	const uint64_t ticks_before_quiesce = d.vbl_ticks;
	NSDisplayQuiesce(&d);
	CHECK(!NSDisplayIRQAsserted(&d));
	CHECK(d.control == 0 && d.irq_status == 0 && d.irq_mask == 0);
	CHECK(d.vbl_ticks == ticks_before_quiesce);

	wr(&d, NS_DISPLAY_REG_CONTROL, NS_DISPLAY_CONTROL_ENABLE);
	wr(&d, NS_DISPLAY_REG_IRQ_MASK, NS_DISPLAY_IRQ_VBL);
	NSDisplayVBLTick(&d);
	CHECK(NSDisplayIRQAsserted(&d));
	NSDisplayReset(&d);
	CHECK(!NSDisplayIRQAsserted(&d));
	CHECK(recorder.count == 8 && !recorder.levels[7]);
	CHECK(d.irq_status == 0 && d.irq_mask == 0 && d.control == 0);
	CHECK(d.initialized);
	CHECK(d.reads == 0 && d.writes == 0 && d.vbl_ticks == 0);
}

struct DisplayPICLink {
	OpenPICDevice *pic;
	unsigned source;
};

static void display_to_pic(void *opaque, bool asserted)
{
	DisplayPICLink *link = (DisplayPICLink *)opaque;
	if (asserted)
		OpenPICRaiseInput(link->pic, link->source);
	else
		OpenPICLowerInput(link->pic, link->source);
}

static void test_openpic_level_composition()
{
	const uint32_t pic_base = 0xf3040000u;
	OpenPICDevice pic;
	OpenPICReset(&pic, pic_base);
	OpenPICWrite(&pic, pic_base + 0x10000u +
	             (OPENPIC_IRQ_DISPLAY << 5), 4,
	             OPENPIC_IVPR_SENSE |
	             (8u << OPENPIC_IVPR_PRIO_SHIFT) | 0x5au);
	OpenPICWrite(&pic, pic_base + 0x10000u +
	             (OPENPIC_IRQ_DISPLAY << 5) + 0x10u, 4, 1u);
	OpenPICWrite(&pic, pic_base + 0x20080u, 4, 0);

	NSDisplayDevice d = {};
	NSDisplayInit(&d);
	DisplayPICLink link = { &pic, OPENPIC_IRQ_DISPLAY };
	NSDisplayBindIRQOutput(&d, display_to_pic, &link);
	wr(&d, NS_DISPLAY_REG_CONTROL, NS_DISPLAY_CONTROL_ENABLE);
	wr(&d, NS_DISPLAY_REG_IRQ_MASK, NS_DISPLAY_IRQ_VBL);

	NSDisplayVBLTick(&d);
	CHECK(OpenPICOutputAsserted(&pic));
	CHECK(OpenPICRead(&pic, pic_base + 0x200a0u, 4) == 0x5au);
	CHECK(!OpenPICOutputAsserted(&pic)); /* active until EOI */

	/* A level EOI without device ACK must immediately reassert. */
	OpenPICWrite(&pic, pic_base + 0x200b0u, 4, 0);
	CHECK(OpenPICOutputAsserted(&pic));
	CHECK(OpenPICRead(&pic, pic_base + 0x200a0u, 4) == 0x5au);

	/* ACK/lower before EOI retires this delivery cleanly. */
	wr(&d, NS_DISPLAY_REG_IRQ_ACK, NS_DISPLAY_IRQ_VBL);
	OpenPICWrite(&pic, pic_base + 0x200b0u, 4, 0);
	CHECK(!OpenPICOutputAsserted(&pic));
	CHECK(!NSDisplayIRQAsserted(&d));
	CHECK(pic.raises[OPENPIC_IRQ_DISPLAY] == 1);
	CHECK(pic.lowers == 1);

	/*
	 * A new VBL between ACK and EOI is not lost: it relatches while the prior
	 * vector remains active, then reasserts when that EOI opens the source.
	 */
	NSDisplayVBLTick(&d);
	CHECK(OpenPICOutputAsserted(&pic));
	CHECK(OpenPICRead(&pic, pic_base + 0x200a0u, 4) == 0x5au);
	wr(&d, NS_DISPLAY_REG_IRQ_ACK, NS_DISPLAY_IRQ_VBL);
	CHECK(!NSDisplayIRQAsserted(&d));
	NSDisplayVBLTick(&d);
	CHECK(NSDisplayIRQAsserted(&d));
	CHECK(!OpenPICOutputAsserted(&pic));
	OpenPICWrite(&pic, pic_base + 0x200b0u, 4, 0);
	CHECK(OpenPICOutputAsserted(&pic));

	/* Final balanced retirement for the unit-test fixture. */
	CHECK(OpenPICRead(&pic, pic_base + 0x200a0u, 4) == 0x5au);
	wr(&d, NS_DISPLAY_REG_IRQ_ACK, NS_DISPLAY_IRQ_VBL);
	OpenPICWrite(&pic, pic_base + 0x200b0u, 4, 0);
	CHECK(!OpenPICOutputAsserted(&pic));
	CHECK(pic.raises[OPENPIC_IRQ_DISPLAY] == 3);
	CHECK(pic.lowers == 3);
	CHECK(pic.iacks[OPENPIC_IRQ_DISPLAY] == 4);
	CHECK(pic.eois[OPENPIC_IRQ_DISPLAY] == 4);
}

int main()
{
	test_register_contract();
	test_level_latch_and_reset();
	test_openpic_level_composition();
	printf("test_dev_display: %d checks passed\n", n_pass);
	return 0;
}
