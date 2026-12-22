/* PLANTED-TABLE micro-test for the NS_M18 S3 T2 host->NK EXT-injection shim
 * (G(T2) observable C1). The live install needs S2b (unbuilt), so this stands in
 * for a live boot: plant a SYNTHETIC ExcEntryTable / KDP slot at a known guest
 * address, point the shim's resolver at it, and assert an asserted device IRQ
 *   (a) resolves the EXT slot from the current SPRG3-selected table,
 *   (b) vectors via ExcEnter(planted tbl) to the planted vector, and
 *   (c) g_exc_entry_table is NOT consulted on that path.
 * Plus the sentinel guards (0x0 / 0xDEADBEEF / 0xFFFFFFFF => STOP) and a
 * not-hardcoded check (a DIFFERENT planted vector must be followed).
 *
 * Build: make -C SheepShaver/src/machine test_exc_inject */
#include "exc_inject.h"
#include "exc_core.h"
#include "dev_openpic.h"
#include "host_ext_input.hpp"
#include <stdio.h>
#include <assert.h>
#include <stdint.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

/* POISON g_exc_entry_table. The shim MUST NOT consult this global on the
 * injection path; defining it here (exc_inject.cpp / exc_core.cpp never
 * reference it — declaration-only) proves link-independence AND lets us assert
 * the planted result never surfaces any poison field. */
ExcEntryTable g_exc_entry_table = {
	0xBADBAD00u, 0xBADBAD01u, 0xBADBAD02u, 0xBADBAD03u, 0xBADBAD04u
};

#define PLANTED_KDP   0x68ffe000u   /* synthetic KDP base */
#define PLANTED_VECBASE (PLANTED_KDP + 0x360u)
#define PLANTED_VEC   0x50314880u   /* value planted at KDP+0x374 (the NK EXT body) */

/* Fake guest memory: a single readable cell at KDP+0x374 whose value is *ctx.
 * Any read of a different address returns a poison word (would fail an assert if
 * the resolver consulted the wrong slot). */
static uint32_t g_last_read_addr = 0;
static int      g_read_count = 0;

static uint32_t planted_read32(uint32_t addr, void *ctx)
{
	g_last_read_addr = addr;
	g_read_count++;
	if (addr == PLANTED_VECBASE + NK_VECTOR_EXT_SLOT_OFFSET)
		return *(uint32_t *)ctx;
	return 0xCAFEF00Du;   /* wrong slot — must never be returned */
}

/* T4 reader: serves whichever of the three NK vector slots (EXT/SC/PROGRAM) is
 * read, returning the planted value *ctx. Records the slot addr so the test can
 * assert each injector consults ITS slot. A read of any other address returns the
 * poison word (would fail the slot-addr asserts). */
static uint32_t planted_read32_slot(uint32_t addr, void *ctx)
{
	g_last_read_addr = addr;
	g_read_count++;
	if (addr == PLANTED_VECBASE + NK_VECTOR_EXT_SLOT_OFFSET ||
	    addr == PLANTED_KDP + NK_KDP_SC_VECTOR_OFFSET ||
	    addr == PLANTED_KDP + NK_KDP_PROGRAM_VECTOR_OFFSET)
		return *(uint32_t *)ctx;
	return 0xCAFEF00Du;   /* wrong slot — must never be returned */
}

static uint32_t planted_read32_current(uint32_t addr, void *ctx)
{
	g_last_read_addr = addr;
	g_read_count++;
	if (addr == PLANTED_VECBASE + NK_VECTOR_EXT_SLOT_OFFSET ||
	    addr == PLANTED_VECBASE + NK_VECTOR_DEC_SLOT_OFFSET)
		return *(uint32_t *)ctx;
	return 0xCAFEF00Du;
}

struct PlantedCell {
	uint32_t addr;
	uint32_t value;
};

static uint32_t planted_cell_read32(uint32_t addr, void *ctx)
{
	g_last_read_addr = addr;
	g_read_count++;
	PlantedCell *cell = (PlantedCell *)ctx;
	return addr == cell->addr ? cell->value : 0xCAFEF00Du;
}

/* ==========================================================================
 * WP3 Stage 4 part two offline fixture (#3269):
 * Composes the real OpenPIC model (dev_openpic.cpp), HostExtInputLatch
 * (host_ext_input.cpp), delivery/edge predicates (exc_core.cpp), and live
 * EXT injector (exc_inject.cpp) to mirror SetInterruptFlag + nw_pic_output_edge
 * + ExcAsyncPending + deliver_ext_injection_nk with the host edge latch absent
 * (unlatched) and OPENPIC_IRQ_HOST joined.
 * ========================================================================== */
struct Stage4PicJoinedFixture {
	OpenPICDevice pic;
	newsheep::HostExtInputLatch host_latch;
	int dec_pending;
	int pic_ext_pending;
	unsigned kicks;
	unsigned pic_assert_edges;
	unsigned pic_deassert_edges;
	unsigned host_latch_consumes;
	bool pic_joined;

	static void on_pic_output(void *opaque, bool asserted)
	{
		Stage4PicJoinedFixture *self =
			static_cast<Stage4PicJoinedFixture *>(opaque);
		/* Mirrors nw_pic_output_edge -> SheepExcExtSetPending + TriggerInterrupt. */
		self->pic_ext_pending = asserted ? 1 : 0;
		if (asserted) {
			self->pic_assert_edges++;
			self->kicks++;
		} else {
			self->pic_deassert_edges++;
		}
	}

	void init(bool join_pic, bool level_sense)
	{
		dec_pending = 0;
		pic_ext_pending = 0;
		kicks = 0;
		pic_assert_edges = 0;
		pic_deassert_edges = 0;
		host_latch_consumes = 0;
		pic_joined = join_pic;
		host_latch.deassert();

		OpenPICReset(&pic, OPENPIC_CORE99_BASE);
		OpenPICBindOutput(&pic, on_pic_output, this);

		if (join_pic) {
			/* Matches nw_host_irq_pic_configure() in main_unix.cpp:
			 * OPENPIC_IRQ_HOST (0x3F), priority 8, vector OPENPIC_HOST_VECTOR (1),
			 * IDR -> CPU0 (1), CTPR = 0. */
			const uint32_t ivpr =
				(level_sense ? OPENPIC_IVPR_SENSE : 0u) |
				(8u << OPENPIC_IVPR_PRIO_SHIFT) |
				OPENPIC_HOST_VECTOR;
			OpenPICWrite(&pic,
			             OPENPIC_CORE99_BASE + 0x10000u + (OPENPIC_IRQ_HOST << 5),
			             4, ivpr);
			OpenPICWrite(&pic,
			             OPENPIC_CORE99_BASE + 0x10000u + (OPENPIC_IRQ_HOST << 5) + 0x10u,
			             4, 1u);
			OpenPICWrite(&pic, OPENPIC_CORE99_BASE + 0x20080u, 4, 0u);
		}
	}

	/* Mirrors ExcAsyncPending() in sheepshaver_glue.cpp:
	 * DEC latch || PIC output level || host edge latch. */
	bool async_pending() const
	{
		return dec_pending != 0 ||
		       pic_ext_pending != 0 ||
		       host_latch.acquire_pending().valid();
	}

	/* Models SetInterruptFlag with the PIC joined and host edge latch absent:
	 * raises OPENPIC_IRQ_HOST without arming host_latch. */
	void set_interrupt_flag()
	{
		if (pic_joined)
			OpenPICRaiseInput(&pic, OPENPIC_IRQ_HOST);
	}

	void lower_host_input()
	{
		OpenPICLowerInput(&pic, OPENPIC_IRQ_HOST);
	}

	uint32_t iack()
	{
		return (uint32_t)OpenPICRead(&pic, OPENPIC_CORE99_BASE + 0x200A0u, 4);
	}

	void eoi()
	{
		OpenPICWrite(&pic, OPENPIC_CORE99_BASE + 0x200B0u, 4, 0u);
	}

	/* Mirrors deliver_ext_injection_nk(): samples host latch + PIC level,
	 * gates through ExcDeliveryDecision, resolves+injects via ExcInjectExternal,
	 * consumes ONLY the host edge latch (never clears the C1 level-held PIC line). */
	bool poll_ext(uint32_t restart_pc, uint32_t cur_msr, int execute_depth,
	              uint32_t vec_base, ExcGuestRead32 read32, void *ctx,
	              ExcDecision *out_decision, ExcTransition *out_tr,
	              uint32_t *out_vec)
	{
		const newsheep::HostExtInputReceipt host_input =
			host_latch.acquire_pending();
		const bool pic_pending = (pic_ext_pending != 0);
		const int ext_pending =
			(host_input.valid() ? 1 : 0) | (pic_pending ? 1 : 0);

		const ExcDecision d =
			ExcDeliveryDecision(ext_pending, execute_depth, cur_msr, 0u);
		if (out_decision)
			*out_decision = d;
		if (d != EXC_DECIDE_DELIVER)
			return false;

		uint32_t resolved = 0u;
		ExcTransition tr = ExcInjectExternal(restart_pc, cur_msr,
		                                     vec_base, read32, ctx, &resolved);
		if (tr.pc == EXC_PC_UNRESOLVED)
			return false;

		/* Consume only the host edge latch receipt; the PIC output line stays
		 * level-held until OpenPIC IACK or input deassert drops it. */
		if (host_latch.consume(host_input))
			host_latch_consumes++;

		if (out_tr)
			*out_tr = tr;
		if (out_vec)
			*out_vec = resolved;
		return true;
	}
};

static void test_stage4_pic_joined_without_host_latch(void)
{
	const uint32_t msr_ee1 = 0x0000f072u;
	const uint32_t msr_ee0 = 0x00007072u;
	uint32_t slot = PLANTED_VEC;

	/* --- A. Negative controls: neither PIC nor host edge latch asserted --- */
	{
		Stage4PicJoinedFixture f;
		f.init(/*join_pic=*/true, /*level_sense=*/false);

		CHECK(!f.host_latch.acquire_pending().valid());
		CHECK(!OpenPICOutputAsserted(&f.pic));
		CHECK(f.pic_ext_pending == 0);
		CHECK(!f.async_pending());
		CHECK(f.kicks == 0);
		CHECK(!ExcEdgeReRaise(msr_ee0, msr_ee1, f.async_pending()));

		ExcDecision dec = EXC_DECIDE_DELIVER;
		ExcTransition tr = { 0u, 0u, 0u, EXC_PC_UNRESOLVED };
		uint32_t vec = 0x12345678u;
		CHECK(!f.poll_ext(0x90007000u, msr_ee1, 1,
		                  PLANTED_VECBASE, planted_read32, &slot,
		                  &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_NONE);
		CHECK(tr.pc == EXC_PC_UNRESOLVED);
		CHECK(vec == 0x12345678u);
		CHECK(f.pic.iacks_total == 0);
		CHECK(f.host_latch_consumes == 0);

		/* Unjoined PIC + unlatched host latch: SetInterruptFlag raises neither
		 * source and must not deliver EXT. */
		f.init(/*join_pic=*/false, /*level_sense=*/false);
		f.set_interrupt_flag();
		CHECK(!f.host_latch.acquire_pending().valid());
		CHECK(!OpenPICOutputAsserted(&f.pic));
		CHECK(f.pic_ext_pending == 0);
		CHECK(!f.async_pending());
		CHECK(f.kicks == 0);
		CHECK(!f.poll_ext(0x90007000u, msr_ee1, 1,
		                  PLANTED_VECBASE, planted_read32, &slot,
		                  &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_NONE);
	}

	/* --- B. Positive control: SetInterruptFlag with PIC joined (edge input,
	 *        exact nw_host_irq_pic_configure wiring) delivers EXT at PIC level
	 *        with the host edge latch absent/unlatched. --- */
	{
		Stage4PicJoinedFixture f;
		f.init(/*join_pic=*/true, /*level_sense=*/false);

		f.set_interrupt_flag();
		CHECK(!f.host_latch.acquire_pending().valid());
		CHECK(f.pic.raises[OPENPIC_IRQ_HOST] == 1);
		CHECK(OpenPICOutputAsserted(&f.pic));
		CHECK(f.pic_ext_pending == 1);
		CHECK(f.pic_assert_edges == 1);
		CHECK(f.pic_deassert_edges == 0);
		CHECK(f.kicks == 1);
		CHECK(f.async_pending());

		/* MSR[EE]=0 defers WITHOUT dropping the pending PIC-level EXT. */
		ExcDecision dec = EXC_DECIDE_NONE;
		ExcTransition tr = { 0u, 0u, 0u, EXC_PC_UNRESOLVED };
		uint32_t vec = 0u;
		CHECK(!f.poll_ext(0x90007100u, msr_ee0, 1,
		                  PLANTED_VECBASE, planted_read32, &slot,
		                  &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_DEFER_EE);
		CHECK(f.pic_ext_pending == 1);
		CHECK(OpenPICOutputAsserted(&f.pic));
		CHECK(f.async_pending());
		CHECK(!f.host_latch.acquire_pending().valid());

		/* Nested execute (depth != 1) also defers without dropping PIC pending. */
		CHECK(!f.poll_ext(0x90007100u, msr_ee1, 2,
		                  PLANTED_VECBASE, planted_read32, &slot,
		                  &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_DEFER_DEPTH);
		CHECK(f.pic_ext_pending == 1);
		CHECK(f.async_pending());

		/* Enabling MSR[EE] (0 -> 1) fires ExcEdgeReRaise and delivers EXT cleanly
		 * through ExcInjectExternal without touching g_exc_entry_table or the
		 * host edge latch. */
		CHECK(ExcEdgeReRaise(msr_ee0, msr_ee1, f.async_pending()));
		const uint32_t restart_pc = 0x90007200u;
		CHECK(f.poll_ext(restart_pc, msr_ee1, 1,
		                 PLANTED_VECBASE, planted_read32, &slot,
		                 &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_DELIVER);
		CHECK(vec == PLANTED_VEC);
		CHECK(tr.pc == PLANTED_VEC);
		CHECK(tr.pc != g_exc_entry_table.external_entry);
		CHECK(tr.pc != g_exc_entry_table.interrupt_entry);
		CHECK(tr.srr0 == restart_pc);
		CHECK(tr.srr1 == (msr_ee1 & EXC_SRR1_KEEP_MASK));
		CHECK((tr.srr1 & 0x8000u) != 0u);
		CHECK(tr.msr == (msr_ee1 & ~EXC_MSR_CLEAR_MASK));
		CHECK(!ExcDeliverable(tr.msr));
		CHECK(f.host_latch_consumes == 0);
		CHECK(!f.host_latch.acquire_pending().valid());

		/* Level-held output: delivery does NOT clear the PIC line. Inside the
		 * handler (EE=0) it defers; returning via ExcRfi WITHOUT OpenPIC IACK
		 * re-raises EE and re-delivers EXT. */
		CHECK(f.pic_ext_pending == 1);
		CHECK(OpenPICOutputAsserted(&f.pic));
		CHECK(f.async_pending());
		CHECK(!f.poll_ext(tr.pc, tr.msr, 1,
		                  PLANTED_VECBASE, planted_read32, &slot,
		                  &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_DEFER_EE);

		uint32_t rfi_pc = 0u, rfi_msr = 0u;
		ExcRfi(tr.srr0, tr.srr1, tr.msr, &rfi_pc, &rfi_msr);
		CHECK(rfi_pc == restart_pc);
		CHECK(rfi_msr == msr_ee1);
		CHECK(ExcEdgeReRaise(tr.msr, rfi_msr, f.async_pending()));

		ExcTransition tr_redeliver = { 0u, 0u, 0u, EXC_PC_UNRESOLVED };
		CHECK(f.poll_ext(rfi_pc, rfi_msr, 1,
		                 PLANTED_VECBASE, planted_read32, &slot,
		                 &dec, &tr_redeliver, &vec));
		CHECK(dec == EXC_DECIDE_DELIVER);
		CHECK(tr_redeliver.pc == PLANTED_VEC);
		CHECK(f.host_latch_consumes == 0);

		/* OpenPIC acknowledge (IACK) returns OPENPIC_HOST_VECTOR, drops the PIC
		 * output line, clears ExcAsyncPending, and stops further EXT delivery. */
		CHECK(f.iack() == OPENPIC_HOST_VECTOR);
		CHECK(f.pic.iacks[OPENPIC_IRQ_HOST] == 1);
		CHECK(!OpenPICOutputAsserted(&f.pic));
		CHECK(f.pic_ext_pending == 0);
		CHECK(f.pic_deassert_edges == 1);
		CHECK(!f.async_pending());

		ExcRfi(tr_redeliver.srr0, tr_redeliver.srr1, tr_redeliver.msr,
		       &rfi_pc, &rfi_msr);
		CHECK(!ExcEdgeReRaise(tr_redeliver.msr, rfi_msr, f.async_pending()));
		CHECK(!f.poll_ext(rfi_pc, rfi_msr, 1,
		                  PLANTED_VECBASE, planted_read32, &slot,
		                  &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_NONE);

		/* EOI retires the in-service source; line stays quiescent. */
		f.eoi();
		CHECK(f.pic.eois[OPENPIC_IRQ_HOST] == 1);
		CHECK(!OpenPICOutputAsserted(&f.pic));
		CHECK(f.pic_ext_pending == 0);
		CHECK(!f.async_pending());
		CHECK(!f.poll_ext(rfi_pc, rfi_msr, 1,
		                  PLANTED_VECBASE, planted_read32, &slot,
		                  &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_NONE);

		/* Subsequent SetInterruptFlag after EOI delivers to an alternate planted
		 * vector, and an edge arriving while in-service (after IACK, before EOI)
		 * is preserved and re-asserted at EOI rather than dropped. */
		uint32_t alt_vec = 0x50318888u;
		f.set_interrupt_flag();
		CHECK(f.pic_ext_pending == 1);
		CHECK(f.pic_assert_edges == 2);
		CHECK(f.poll_ext(0x90007300u, msr_ee1, 1,
		                 PLANTED_VECBASE, planted_read32, &alt_vec,
		                 &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_DELIVER);
		CHECK(vec == alt_vec);
		CHECK(tr.pc == alt_vec);
		CHECK(f.iack() == OPENPIC_HOST_VECTOR);
		CHECK(f.pic_ext_pending == 0);

		/* Second host event while source 0x3F is still in-service: queued in PIC,
		 * hidden behind servicing priority until EOI, then delivered cleanly. */
		f.set_interrupt_flag();
		CHECK(!OpenPICOutputAsserted(&f.pic));
		CHECK(f.pic_ext_pending == 0);
		CHECK(f.pic.lp_svc_masked == 1);
		f.eoi();
		CHECK(f.pic.eois[OPENPIC_IRQ_HOST] == 2);
		CHECK(OpenPICOutputAsserted(&f.pic));
		CHECK(f.pic_ext_pending == 1);
		CHECK(f.pic_assert_edges == 3);
		CHECK(f.async_pending());
		CHECK(f.poll_ext(0x90007400u, msr_ee1, 1,
		                 PLANTED_VECBASE, planted_read32, &alt_vec,
		                 &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_DELIVER);
		CHECK(tr.pc == alt_vec);
		CHECK(f.iack() == OPENPIC_HOST_VECTOR);
		f.eoi();
		CHECK(f.pic.iacks[OPENPIC_IRQ_HOST] == 3);
		CHECK(f.pic.eois[OPENPIC_IRQ_HOST] == 3);
		CHECK(!f.async_pending());
		CHECK(!f.poll_ext(0x90007400u, msr_ee1, 1,
		                  PLANTED_VECBASE, planted_read32, &alt_vec,
		                  &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_NONE);
		CHECK(f.host_latch_consumes == 0);
	}

	/* --- C. Level-sensitive PIC source: deassert clears pending without IACK,
	 *        and a held level re-asserts across EOI until lowered. --- */
	{
		Stage4PicJoinedFixture f;
		f.init(/*join_pic=*/true, /*level_sense=*/true);

		ExcDecision dec = EXC_DECIDE_NONE;
		ExcTransition tr = { 0u, 0u, 0u, EXC_PC_UNRESOLVED };
		uint32_t vec = 0u;

		/* Raise while EE=0, then deassert before EE enables: delivery stops. */
		f.set_interrupt_flag();
		CHECK(OpenPICOutputAsserted(&f.pic));
		CHECK(f.pic_ext_pending == 1);
		CHECK(f.async_pending());
		CHECK(!f.poll_ext(0x90007500u, msr_ee0, 1,
		                  PLANTED_VECBASE, planted_read32, &slot,
		                  &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_DEFER_EE);
		CHECK(f.pic_ext_pending == 1);

		f.lower_host_input();
		CHECK(!OpenPICOutputAsserted(&f.pic));
		CHECK(f.pic_ext_pending == 0);
		CHECK(!f.async_pending());
		CHECK(!ExcEdgeReRaise(msr_ee0, msr_ee1, f.async_pending()));
		CHECK(!f.poll_ext(0x90007500u, msr_ee1, 1,
		                  PLANTED_VECBASE, planted_read32, &slot,
		                  &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_NONE);

		/* Raise and keep level high across IACK + EOI -> re-asserts and delivers
		 * again; only lowering the input + EOI stops delivery. */
		f.set_interrupt_flag();
		CHECK(f.poll_ext(0x90007600u, msr_ee1, 1,
		                 PLANTED_VECBASE, planted_read32, &slot,
		                 &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_DELIVER);
		CHECK(tr.pc == PLANTED_VEC);
		CHECK(f.iack() == OPENPIC_HOST_VECTOR);
		CHECK(f.pic_ext_pending == 0);
		f.eoi();
		CHECK(OpenPICOutputAsserted(&f.pic));
		CHECK(f.pic_ext_pending == 1);
		CHECK(f.async_pending());
		CHECK(f.poll_ext(0x90007600u, msr_ee1, 1,
		                 PLANTED_VECBASE, planted_read32, &slot,
		                 &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_DELIVER);
		CHECK(f.iack() == OPENPIC_HOST_VECTOR);
		f.lower_host_input();
		f.eoi();
		CHECK(!OpenPICOutputAsserted(&f.pic));
		CHECK(f.pic_ext_pending == 0);
		CHECK(!f.async_pending());
		CHECK(!f.poll_ext(0x90007600u, msr_ee1, 1,
		                  PLANTED_VECBASE, planted_read32, &slot,
		                  &dec, &tr, &vec));
		CHECK(dec == EXC_DECIDE_NONE);
		CHECK(f.host_latch_consumes == 0);
	}
}

/* Model a PIC-owned producer: check the reserved source and raise under one
 * PIC region lock in production. Run those operations serially here to place
 * the posts on either side of real IACK/EOI. The two host flags only model
 * distinct host work items; this fixture does not run Set/ClearInterruptFlag. */
static void test_stage4_pic_owned_producer()
{
	Stage4PicJoinedFixture f;
	f.init(/*join_pic=*/true, /*level_sense=*/false);
	const unsigned host = OPENPIC_IRQ_HOST;
	const unsigned other = OPENPIC_IRQ_VIA_CUDA;
	const uint32_t other_vector = 7u;
	const uint32_t other_ivpr = OPENPIC_CORE99_BASE + 0x10000u + (other << 5);
	OpenPICWrite(&f.pic, other_ivpr, 4, (9u << OPENPIC_IVPR_PRIO_SHIFT) | other_vector);
	OpenPICWrite(&f.pic, other_ivpr + 0x10u, 4, 1u);

	const uint32_t old_work = 1u;
	const uint32_t new_work = 2u;
	uint32_t flags = 0u;
	auto post = [&](uint32_t flag) {
		flags |= flag;
		return OpenPICTryRaiseEdge(&f.pic, host);
	};

	CHECK(post(old_work));
	OpenPICRaiseInput(&f.pic, other);
	CHECK(f.iack() == other_vector);
	/* The shared output went low, but the higher-priority IACK did not
	 * acknowledge the host source. Only per-source pending can coalesce here. */
	CHECK(!OpenPICOutputAsserted(&f.pic));
	CHECK(OpenPICSourcePending(&f.pic, host));
	CHECK(!post(old_work));
	CHECK(f.pic.raises[host] == 1);
	f.eoi();
	CHECK(OpenPICOutputAsserted(&f.pic));
	CHECK(f.iack() == OPENPIC_HOST_VECTOR);
	CHECK(!OpenPICSourcePending(&f.pic, host));
	CHECK(OpenPICSourceServicing(&f.pic, host));

	/* New work can arrive before the old work is cleared. The host source
	 * can queue again immediately after its IACK, even while it is in service. */
	CHECK(post(new_work));
	flags &= ~old_work;
	CHECK(flags == new_work);
	CHECK(!post(new_work));
	CHECK(OpenPICSourcePending(&f.pic, host));
	CHECK(!OpenPICOutputAsserted(&f.pic));
	CHECK(f.pic.raises[host] == 2);
	f.eoi();
	CHECK(OpenPICOutputAsserted(&f.pic));
	CHECK(f.iack() == OPENPIC_HOST_VECTOR);
	f.eoi();
	CHECK(f.pic.iacks[host] == 2);
	CHECK(f.pic.eois[host] == 2);
	CHECK(!OpenPICSourceServicing(&f.pic, host));
	CHECK(!f.async_pending());

	/* Restart drops an unacknowledged request and lets the next boot post. */
	CHECK(post(new_work));
	CHECK(OpenPICSourcePending(&f.pic, host));
	f.init(/*join_pic=*/true, /*level_sense=*/false);
	flags = 0u;
	CHECK(!OpenPICSourcePending(&f.pic, host));
	CHECK(!OpenPICSourceServicing(&f.pic, host));
	CHECK(!f.async_pending());
	CHECK(post(old_work));
	CHECK(f.iack() == OPENPIC_HOST_VECTOR);
	f.eoi();
	CHECK(f.pic.raises[host] == 1);
	CHECK(f.pic.iacks[host] == 1);
	CHECK(f.pic.eois[host] == 1);
	CHECK(!f.async_pending());
}

int main()
{
	/* (a) resolve reads the EXT slot from the current planted vector table. */
	uint32_t slot = PLANTED_VEC;
	g_read_count = 0;
	uint32_t vec = ExcResolveNkCurrentExtVector(PLANTED_VECBASE, planted_read32, &slot);
	CHECK(vec == PLANTED_VEC);
	CHECK(g_last_read_addr == PLANTED_VECBASE + 0x14u);
	CHECK(g_read_count == 1);                          /* exactly one read — cacheable */

	/* DEC is also selected through the current SPRG3 table. This matters while
	 * the power service selects VecBaseIdle: resolving System KDP+0x384 there
	 * enters the scheduler instead of the table's direct wake continuation. */
	uint32_t dec_slot = 0x50319dfcu;
	g_read_count = 0;
	uint32_t dec_vec = ExcResolveNkVector(PLANTED_VECBASE,
	                                      NK_VECTOR_DEC_SLOT_OFFSET,
	                                      planted_read32_current, &dec_slot);
	CHECK(dec_vec == dec_slot);
	CHECK(g_last_read_addr == PLANTED_VECBASE + 0x24u);
	CHECK(g_read_count == 1);

	/* A pre-install SPRG3 is zero. The generic DEC/SC/PROGRAM resolver must not
	 * turn low-memory slot +0x24 into a false-positive vector, and it must not
	 * call the reader at all for any poisoned table base. */
	g_read_count = 0;
	CHECK(ExcResolveNkVector(0u, NK_VECTOR_DEC_SLOT_OFFSET,
	                         planted_read32_current, &dec_slot) == 0u);
	CHECK(ExcResolveNkVector(0xDEADBEEFu, NK_VECTOR_DEC_SLOT_OFFSET,
	                         planted_read32_current, &dec_slot) == 0u);
	CHECK(ExcResolveNkVector(0xFFFFFFFFu, NK_VECTOR_DEC_SLOT_OFFSET,
	                         planted_read32_current, &dec_slot) == 0u);
	CHECK(g_read_count == 0);

	/* (b) ExcInjectExternal vectors via ExcEnter(planted tbl) to the planted
	 * vector, with the PEM transition applied byte-for-byte (masks = LAW). */
	uint32_t out_vec = 0;
	const uint32_t restart = 0x90001234u;
	const uint32_t msr_in  = 0x0000f072u;   /* the live NK MSR shape (EE=1) */
	ExcTransition t = ExcInjectExternal(restart, msr_in,
	                                    PLANTED_VECBASE, planted_read32, &slot, &out_vec);
	CHECK(out_vec == PLANTED_VEC);
	CHECK(t.pc   == PLANTED_VEC);                       /* dispatched to the planted vector */
	CHECK(t.srr0 == restart);                          /* EXT saves restart PC verbatim */
	CHECK(t.srr1 == (msr_in & EXC_SRR1_KEEP_MASK));    /* PEM mask, untouched */
	CHECK(t.msr  == (msr_in & ~EXC_MSR_CLEAR_MASK));   /* PEM mask, untouched */

	/* (c) g_exc_entry_table is NOT consulted — no poison field surfaces. */
	CHECK(t.pc != g_exc_entry_table.external_entry);
	CHECK(t.pc != g_exc_entry_table.interrupt_entry);
	CHECK(t.pc != g_exc_entry_table.syscall_entry);
	CHECK(t.pc != g_exc_entry_table.program_entry);

	/* Not-hardcoded: plant a DIFFERENT vector; the shim must follow the live
	 * table, not a baked-in 0x50314880. */
	uint32_t alt = 0x50319999u;
	ExcTransition t2 = ExcInjectExternal(0x90002000u, msr_in,
	                                     PLANTED_VECBASE, planted_read32, &alt, &out_vec);
	CHECK(out_vec == alt);
	CHECK(t2.pc == alt);

	/* Sentinel guards => UNRESOLVED (the EXPECTED gated-ON state pre-S2b). */
	uint32_t z    = 0x00000000u;
	uint32_t dead = 0xDEADBEEFu;
	uint32_t allf = 0xFFFFFFFFu;
	CHECK(ExcResolveNkCurrentExtVector(PLANTED_VECBASE, planted_read32, &z)    == 0u);
	CHECK(ExcResolveNkCurrentExtVector(PLANTED_VECBASE, planted_read32, &dead) == 0u);
	CHECK(ExcResolveNkCurrentExtVector(PLANTED_VECBASE, planted_read32, &allf) == 0u);
	CHECK(ExcResolveNkCurrentExtVector(0u, planted_read32, &slot) == 0u);

	/* Unresolved inject => pc = EXC_PC_UNRESOLVED, out_vector = 0 (caller STOPs). */
	ExcTransition tu = ExcInjectExternal(0x90003000u, msr_in,
	                                     PLANTED_VECBASE, planted_read32, &z, &out_vec);
	CHECK(out_vec == 0u);
	CHECK(tu.pc == EXC_PC_UNRESOLVED);

	/* A null reader is also UNRESOLVED (defensive). */
	CHECK(ExcResolveNkCurrentExtVector(PLANTED_VECBASE, NULL, &slot) == 0u);

	/* ============================================================
	 * NS_M18 S3-impl T4 — sc / program injectors (same planted-table
	 * contract, the SYNCHRONOUS seams). Plant per-slot values and assert each
	 * injector (a) reads ITS slot (SC=KDP+0x390 / PROGRAM=KDP+0x37c), (b) vectors
	 * via ExcEnter to the planted vector with the right exc class, (c) never
	 * consults g_exc_entry_table, and (d) honors the sentinel STOP. */
	{
		uint32_t sc_vec   = 0x50314ac0u;   /* NK-published sc handler */
		uint32_t prog_vec = 0x50314700u;   /* NK-published program handler */

		/* sc: reads KDP+0x390 and ExcEnter's EXC_SC saves the architectural
		 * continuation, SRR0 = address of sc + 4. */
		uint32_t scout = 0;
		g_read_count = 0;
		ExcTransition ts = ExcInjectSyscall(0x90004000u, msr_in,
		                                    PLANTED_KDP, planted_read32_slot, &sc_vec, &scout);
		CHECK(g_last_read_addr == PLANTED_KDP + NK_KDP_SC_VECTOR_OFFSET);  /* 0x390 */
		CHECK(NK_KDP_SC_VECTOR_OFFSET == 0x390u);
		CHECK(scout == sc_vec);
		CHECK(ts.pc == sc_vec);
		CHECK(ts.pc != g_exc_entry_table.syscall_entry);   /* poison not surfaced */
		CHECK(ts.pc != g_exc_entry_table.program_entry);
		CHECK(ts.srr0 == 0x90004004u);

		/* not-hardcoded: a different planted sc vector is followed. */
		uint32_t sc_alt = 0x5031abcdu;
		ExcTransition ts2 = ExcInjectSyscall(0x90004100u, msr_in,
		                                     PLANTED_KDP, planted_read32_slot, &sc_alt, &scout);
		CHECK(scout == sc_alt);
		CHECK(ts2.pc == sc_alt);

		/* program: reads KDP+0x37c, EXC_PROGRAM. */
		uint32_t pout = 0;
		ExcTransition tp = ExcInjectProgram(0x90005000u, msr_in,
		                                    PLANTED_KDP, planted_read32_slot, &prog_vec, &pout);
		CHECK(g_last_read_addr == PLANTED_KDP + NK_KDP_PROGRAM_VECTOR_OFFSET);  /* 0x37c */
		CHECK(NK_KDP_PROGRAM_VECTOR_OFFSET == 0x37cu);
		CHECK(pout == prog_vec);
		CHECK(tp.pc == prog_vec);
		CHECK(tp.pc != g_exc_entry_table.program_entry);   /* poison not surfaced */

		/* sentinel STOP for both synchronous injectors (the pre-S2b gated-ON state). */
		uint32_t dead2 = 0xDEADBEEFu;
		ExcTransition tsu = ExcInjectSyscall(0x90006000u, msr_in,
		                                     PLANTED_KDP, planted_read32_slot, &dead2, &scout);
		CHECK(scout == 0u);
		CHECK(tsu.pc == EXC_PC_UNRESOLVED);
		ExcTransition tpu = ExcInjectProgram(0x90006100u, msr_in,
		                                     PLANTED_KDP, planted_read32_slot, &dead2, &pout);
		CHECK(pout == 0u);
		CHECK(tpu.pc == EXC_PC_UNRESOLVED);
	}

	/* DSI follows slot 3 in whichever table SPRG3 currently selects. This
	 * prevents an injector from baking in either physical vector 0x300 or one
	 * system-table address when Alternate or MemRetry is current. */
	{
		static const uint32_t table_bases[] = {
			PLANTED_KDP + 0x360u,
			PLANTED_KDP + 0x420u,
			PLANTED_KDP + 0x4e0u
		};
		static const uint32_t vectors[] = {
			0x50313a80u, 0x50313aa0u, 0x50313ac0u
		};
		const uint32_t fault_pc = 0x12345000u;

		CHECK(NK_VECTOR_DSI_SLOT_OFFSET == 0x0cu);
		for (unsigned i = 0; i < sizeof(table_bases) / sizeof(table_bases[0]); i++) {
			PlantedCell cell = {
				table_bases[i] + NK_VECTOR_DSI_SLOT_OFFSET,
				vectors[i]
			};
			uint32_t dout = 0u;
			g_read_count = 0;
			ExcTransition td = ExcInjectDataStorage(
				fault_pc, msr_in, table_bases[i], planted_cell_read32, &cell, &dout);
			CHECK(g_read_count == 1);
			CHECK(g_last_read_addr == table_bases[i] + 0x0cu);
			CHECK(dout == vectors[i]);
			CHECK(td.pc == vectors[i]);
			CHECK(td.srr0 == fault_pc);
			CHECK(td.srr1 == (msr_in & EXC_SRR1_KEEP_MASK));
			CHECK(td.msr == (msr_in & ~EXC_MSR_CLEAR_MASK));
			CHECK(td.pc != g_exc_entry_table.data_storage_entry);
		}

		PlantedCell alternate = {
			table_bases[0] + NK_VECTOR_DSI_SLOT_OFFSET, 0x5031d51cu
		};
		uint32_t dout = 0u;
		ExcTransition td_alt = ExcInjectDataStorage(
			fault_pc, msr_in, table_bases[0], planted_cell_read32, &alternate, &dout);
		CHECK(dout == alternate.value);
		CHECK(td_alt.pc == alternate.value);

		static const uint32_t sentinels[] = { 0u, 0xDEADBEEFu, 0xFFFFFFFFu };
		for (unsigned i = 0; i < sizeof(sentinels) / sizeof(sentinels[0]); i++) {
			PlantedCell poisoned = {
				table_bases[0] + NK_VECTOR_DSI_SLOT_OFFSET, sentinels[i]
			};
			ExcTransition tu = ExcInjectDataStorage(
				fault_pc, msr_in, table_bases[0], planted_cell_read32, &poisoned, &dout);
			CHECK(dout == 0u);
			CHECK(tu.pc == EXC_PC_UNRESOLVED);
		}

		PlantedCell valid = {
			table_bases[0] + NK_VECTOR_DSI_SLOT_OFFSET, vectors[0]
		};
		g_read_count = 0;
		CHECK(ExcInjectDataStorage(fault_pc, msr_in, 0u,
		                           planted_cell_read32, &valid, &dout).pc
		      == EXC_PC_UNRESOLVED);
		CHECK(ExcInjectDataStorage(fault_pc, msr_in, 0xDEADBEEFu,
		                           planted_cell_read32, &valid, &dout).pc
		      == EXC_PC_UNRESOLVED);
		CHECK(ExcInjectDataStorage(fault_pc, msr_in, 0xFFFFFFFFu,
		                           planted_cell_read32, &valid, &dout).pc
		      == EXC_PC_UNRESOLVED);
		CHECK(g_read_count == 0);
		CHECK(ExcInjectDataStorage(fault_pc, msr_in, table_bases[0],
		                           NULL, &valid, &dout).pc
		      == EXC_PC_UNRESOLVED);
	}

	test_stage4_pic_joined_without_host_latch();
	test_stage4_pic_owned_producer();

	printf("test_exc_inject: %d checks passed\n", n_pass);
	return 0;
}
