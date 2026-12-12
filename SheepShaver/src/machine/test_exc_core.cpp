/* Standalone unit test for exc_core.cpp — OEA exception-transition math.
 * Machine Layer M3a (docs/archive/2026-06/superpowers/plans/2026-06-10-machine-layer-m3a.md §Task 1).
 * Build: make -C SheepShaver/src/machine test */
#include "exc_core.h"
#include "ppc_encode.h"
#include <stdio.h>
#include <assert.h>
#include <stdint.h>
#include <initializer_list>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

int main()
{
	/* --- Test 1: ExcDeliverable (EE = MSR bit 15 = 0x8000) --- */
	CHECK( ExcDeliverable(0xf072));  /* 0xf072 has EE=1 -> deliverable */
	CHECK(!ExcDeliverable(0x7072));  /* 0x7072 EE=0 -> not deliverable (anti-vacuity: differs by EE only) */
	CHECK( ExcDeliverable(0x8000));  /* minimum: just EE set */

	/* --- Test 1b: exact 7400 scalar DSI syndrome matrix. Literals are
	 * independent of the implementation switch so a transposed IBM bit cannot
	 * make both sides agree. */
	uint32_t dsisr = 0u;
	CHECK(ExcDataStorageSyndrome(EXC_DSI_TRANSLATION_MISS, 0, &dsisr) &&
	      dsisr == 0x40000000u);
	CHECK(ExcDataStorageSyndrome(EXC_DSI_TRANSLATION_MISS, 1, &dsisr) &&
	      dsisr == 0x42000000u);
	CHECK(ExcDataStorageSyndrome(EXC_DSI_PROTECTION, 0, &dsisr) &&
	      dsisr == 0x08000000u);
	CHECK(ExcDataStorageSyndrome(EXC_DSI_PROTECTION, 1, &dsisr) &&
	      dsisr == 0x0a000000u);
	CHECK(ExcDataStorageSyndrome(EXC_DSI_UNSUPPORTED_DIRECT_STORE, 0, &dsisr) &&
	      dsisr == 0x04000000u);
	CHECK(ExcDataStorageSyndrome(EXC_DSI_UNSUPPORTED_DIRECT_STORE, 1, &dsisr) &&
	      dsisr == 0x06000000u);
	dsisr = 0xdeadbeefu;
	CHECK(!ExcDataStorageSyndrome((ExcDataStorageCause)99, 0, &dsisr) &&
	      dsisr == 0xdeadbeefu);
	CHECK(!ExcDataStorageSyndrome(EXC_DSI_TRANSLATION_MISS, 0, NULL));

	/* Legacy KDP shim: low-only SRR1 leaves CR1-3 clear as before; target VEC
	 * is retained in its exact ABI splice instead of being silently discarded. */
	CHECK(ExcKdpShimCrSplice(0x0000f072u, 0xa5a5a5a5u) == 0xa000a5a5u);
	CHECK(ExcKdpShimCrSplice(0x0200f072u, 0xa5a5a5a5u) == 0xa200a5a5u);

	/* --- Test 2: Entry MSR transform (ExcEnter output .msr) --- */
	{
		ExcEntryTable tbl = { 0x504268a0u, 0x50312cb0u };
		/* 0xFFFFFFFF -> LITERAL 0xFDFB10C9: catches over- AND under-clearing,
		 * VEC/PMM clearing, ILE->LE, and ME/IP
		 * preservation. MUST be a literal, not ~EXC_MSR_CLEAR_MASK - the macro-relative
		 * form is tautological (a one-bit mask typo passes by construction; a dropped-SE
		 * mutant survived the suite until this was pinned - quality-review finding). */
		ExcTransition t = ExcEnter(0x00001000u, 0xFFFFFFFFu, EXC_DECREMENTER, &tbl);
		CHECK(t.msr == 0xFDFB10C9u);
		/* 0xf072 -> 0x1040 (hand-derived above: the boot-real transform) */
		ExcTransition t2 = ExcEnter(0x00001000u, 0xf072u, EXC_DECREMENTER, &tbl);
		CHECK(t2.msr == 0x1040u);
		/* FE0|SE|BE|FE1 cluster (0x0F00): all in the clear mask AND in the RFI mask, so
		 * round-trip tests cannot distinguish wrongly-preserved from cleared - pin here. */
		ExcTransition t3 = ExcEnter(0x00001000u, 0x0F00u, EXC_DECREMENTER, &tbl);
		CHECK(t3.msr == 0u);
		CHECK(ExcEnter(0x00001000u, 0x00010000u, EXC_DECREMENTER, &tbl).msr ==
		      0x00010001u); /* ILE=1 selects handler LE=1 */
		CHECK(ExcEnter(0x00001000u, 0x00000001u, EXC_DECREMENTER, &tbl).msr ==
		      0u);          /* interrupted LE cannot survive ILE=0 */
	}

	/* --- Test 3: SRR1 = cur_msr & EXC_SRR1_KEEP_MASK --- */
	{
		ExcEntryTable tbl = { 0x504268a0u, 0x50312cb0u };
		ExcTransition t1 = ExcEnter(0x00001000u, 0xFFFFFFFFu, EXC_DECREMENTER, &tbl);
		CHECK(t1.srr1 == 0x0200FFFFu);
		ExcTransition t2 = ExcEnter(0x00001000u, 0xf072u, EXC_DECREMENTER, &tbl);
		CHECK(t2.srr1 == 0xf072u);  /* boot-real equivalence: honest composition == legacy fiction */
	}

	/* --- Test 4: SRR0 semantics — DEC/EXT restart verbatim; SC = sc_addr+4 --- */
	{
		ExcEntryTable tbl = { 0x504268a0u, 0x50312cb0u };
		uint32_t restart = 0x50326880u;
		ExcTransition td = ExcEnter(restart, 0xf072u, EXC_DECREMENTER, &tbl);
		CHECK(td.srr0 == restart);
		ExcTransition te = ExcEnter(restart, 0xf072u, EXC_EXTERNAL, &tbl);
		CHECK(te.srr0 == restart);
		uint32_t sc_addr = 0x50312250u;
		ExcTransition ts = ExcEnter(sc_addr, 0xf072u, EXC_SC, &tbl);
		CHECK(ts.srr0 == sc_addr + 4u);
	}

	/* --- Test 5: Dispatch targets --- */
	{
		ExcEntryTable tbl = { 0x504268a0u, 0x50312cb0u };
		ExcTransition td = ExcEnter(0x00001000u, 0xf072u, EXC_DECREMENTER, &tbl);
		CHECK(td.pc == tbl.interrupt_entry);
		ExcTransition te = ExcEnter(0x00001000u, 0xf072u, EXC_EXTERNAL, &tbl);
		CHECK(te.pc == tbl.interrupt_entry);
		ExcTransition ts = ExcEnter(0x00001000u, 0xf072u, EXC_SC, &tbl);
		CHECK(ts.pc == tbl.syscall_entry);
		/* Zero syscall entry -> EXC_PC_UNRESOLVED */
		ExcEntryTable tbl0 = { 0x504268a0u, 0u };
		ExcTransition tu = ExcEnter(0x00001000u, 0xf072u, EXC_SC, &tbl0);
		CHECK(tu.pc == EXC_PC_UNRESOLVED);
	}

	/* --- Test 6: ExcRfi both directions + alignment mask --- */
	{
		uint32_t out_pc, out_msr;
		/* SRR1 saturated, MSR=0 -> only RFI_MASK bits survive from SRR1 */
		ExcRfi(0x00001000u, 0xFFFFFFFFu, 0u, &out_pc, &out_msr);
		CHECK(out_msr == 0x0200FF77u);
		/* SRR1=0, MSR saturated -> non-RFI_MASK bits come from cur_msr */
		ExcRfi(0x00001000u, 0u, 0xFFFFFFFFu, &out_pc, &out_msr);
		CHECK(out_msr == 0xFDFF0088u);
		/* SRR0 alignment: low 2 bits cleared */
		ExcRfi(0x00001003u, 0u, 0u, &out_pc, &out_msr);
		CHECK(out_pc == (0x00001003u & ~3u));  /* = 0x00001000 */
	}

	/* --- Test 7: Round-trip ExcEnter -> ExcRfi restores pc and msr exactly ---
	 *   The MPC7400 saves VEC plus MSR[16..31] in SRR1, retains ILE while
	 *   selecting handler LE from it, and lets rfi restore VEC, PMM, and the
	 *   implemented low fields.  The three broad test values below keep POW
	 *   (bit 18 = 0x40000) clear because POW is deliberately not restorable.
	 *   Documented loss: POW IS in EXC_MSR_CLEAR_MASK -> cleared on entry and
	 *   not captured in SRR1 -> not restorable by rfi. Asserted below. */
	{
		ExcEntryTable tbl = { 0x504268a0u, 0x50312cb0u };
		uint32_t P = 0x50326880u;  /* aligned restart PC */
		static const uint32_t cases[] = { 0xf072u, 0x9032u, 0xAAAAAAAAu };
		for (int i = 0; i < 3; i++) {
			uint32_t M = cases[i];
			ExcTransition t = ExcEnter(P, M, EXC_DECREMENTER, &tbl);
			uint32_t out_pc, out_msr;
			ExcRfi(t.srr0, t.srr1, t.msr, &out_pc, &out_msr);
			CHECK(out_pc  == P);
			CHECK(out_msr == M);
		}
		/* Target-specific combined case: VEC, ILE, and PMM survive the
		 * entry/rfi pair, while handler LE is derived from ILE during entry. */
		{
			const uint32_t M = 0x02010004u; /* VEC | ILE | PMM, LE initially clear */
			ExcTransition t = ExcEnter(P, M, EXC_DECREMENTER, &tbl);
			CHECK(t.srr1 == 0x02000004u);
			CHECK(t.msr == 0x00010001u);    /* ILE retained, LE selected from ILE */
			uint32_t out_pc, out_msr;
			ExcRfi(t.srr0, t.srr1, t.msr, &out_pc, &out_msr);
			CHECK(out_pc == P);
			CHECK(out_msr == M);
		}
		/* Documented-loss case: POW = 0x40000 is cleared on entry and excluded
		 * from the target SRR1 keep set -> rfi cannot restore it. */
		uint32_t M_pow = 0x00040000u;  /* only the POW bit */
		ExcTransition tp = ExcEnter(P, M_pow, EXC_DECREMENTER, &tbl);
		uint32_t out_pc2, out_msr2;
		ExcRfi(tp.srr0, tp.srr1, tp.msr, &out_pc2, &out_msr2);
		CHECK(out_msr2 != M_pow);  /* POW lost -- architecturally correct */
	}

	/* --- Test 8: EXC_PROGRAM (FE1F-service-surface Task A, plan rev 3) ---
	 * Trap-type program exception (vector 0x700). Existing tests above are
	 * untouched (extend, never edit). */
	{
		ExcEntryTable tbl = { 0x504268a0u, 0x50312cb0u, 0x50314700u };

		/* 8a: SRR0 = the trap instruction itself, VERBATIM (no +4 — PEM: SRR1
		 * bit 15 = 0, SRR0 points at the offending tw/twi). The live anchor:
		 * the slot-8 twi at 0x5046e8e0. */
		uint32_t twi_addr = 0x5046e8e0u;
		ExcTransition tp = ExcEnter(twi_addr, 0xf072u, EXC_PROGRAM, &tbl);
		CHECK(tp.srr0 == twi_addr);

		/* 8b: SRR1 = (msr & KEEP_MASK) | trap bit — the trap-cause literal is
		 * TEST-PINNED (PEM program-interrupt SRR1 bit 14 = 0x00020000; a literal,
		 * not the macro — same anti-tautology rule as Test 2). */
		CHECK(tp.srr1 == (0xf072u | 0x00020000u));
		ExcTransition tps = ExcEnter(twi_addr, 0xFFFFFFFFu, EXC_PROGRAM, &tbl);
		CHECK(tps.srr1 == 0x0202FFFFu);  /* VEC + low-16 keep + trap bit */

		/* 8c: entry MSR transform is class-independent (masks are LAW). */
		CHECK(tps.msr == 0xFDFB10C9u);   /* same literal Test 2 pins for DEC */

		/* 8d: dispatch target = program_entry; zero -> EXC_PC_UNRESOLVED. */
		CHECK(tp.pc == tbl.program_entry);
		ExcEntryTable tbl0 = { 0x504268a0u, 0x50312cb0u, 0u };
		ExcTransition tu = ExcEnter(twi_addr, 0xf072u, EXC_PROGRAM, &tbl0);
		CHECK(tu.pc == EXC_PC_UNRESOLVED);

		/* 8e: anti-vacuity — the trap bit is PROGRAM-only; the other classes'
		 * SRR1 stays pure masked-MSR (no cause-bit leakage). */
		CHECK((ExcEnter(twi_addr, 0xf072u, EXC_DECREMENTER, &tbl).srr1 & 0x00020000u) == 0u);
		CHECK((ExcEnter(twi_addr, 0xf072u, EXC_EXTERNAL,    &tbl).srr1 & 0x00020000u) == 0u);
		CHECK((ExcEnter(twi_addr, 0xf072u, EXC_SC,          &tbl).srr1 & 0x00020000u) == 0u);

		/* 8f: two-field aggregate initializers (the pre-Task-A form) leave
		 * program_entry zero-initialized -> UNRESOLVED, not garbage. */
		ExcEntryTable tbl_legacy = { 0x504268a0u, 0x50312cb0u };
		ExcTransition tl = ExcEnter(twi_addr, 0xf072u, EXC_PROGRAM, &tbl_legacy);
		CHECK(tl.pc == EXC_PC_UNRESOLVED);

		/* 8g: rfi round trip — SRR0 verbatim means rfi would RE-EXECUTE the trap
		 * site; the real 0x700 handler advances past it via its own r10+4
		 * protocol, not via SRR0. Pin the raw ExcRfi reading anyway: pc back =
		 * the twi address; the trap bit (above the 16-bit RFI window) does NOT
		 * leak into the restored MSR. */
		uint32_t out_pc, out_msr;
		ExcRfi(tp.srr0, tp.srr1, tp.msr, &out_pc, &out_msr);
		CHECK(out_pc == twi_addr);
		CHECK((out_msr & 0x00020000u) == 0u);
	}

	/* --- Test 9: EXC_EXTERNAL entry-point discrimination (Wave-2 W2-3 LAW
	 * edit; extend-never-edit — all earlier EXT checks use <=3-field tables
	 * whose external_entry is zero-initialized and so pin the FALLBACK arm
	 * unchanged). Q-W2 verdict (EE-CHAIN-RECON.md §W2S-2): the NK
	 * discriminates by entry point; EXT's published handler is distinct. */
	{
		/* 9a: external_entry nonzero -> consumed (the live default candidate). */
		ExcEntryTable tbl4 = { 0x50412b1cu, 0x50314ac0u, 0x50314700u, 0x50314880u };
		ExcTransition te = ExcEnter(0x00001000u, 0xf072u, EXC_EXTERNAL, &tbl4);
		CHECK(te.pc == tbl4.external_entry);
		CHECK(te.pc != tbl4.interrupt_entry);  /* anti-vacuous: targets differ */

		/* 9b: DEC is UNAFFECTED by external_entry (still interrupt_entry). */
		CHECK(ExcEnter(0x00001000u, 0xf072u, EXC_DECREMENTER, &tbl4).pc
		      == tbl4.interrupt_entry);

		/* 9c: fallback arm — external_entry=0 keeps the shared-entry shape. */
		ExcEntryTable tbl0 = { 0x50412b1cu, 0x50314ac0u, 0x50314700u, 0u };
		CHECK(ExcEnter(0x00001000u, 0xf072u, EXC_EXTERNAL, &tbl0).pc
		      == tbl0.interrupt_entry);

		/* 9d: both-zero -> EXC_PC_UNRESOLVED (the caller's loud-abort guard). */
		ExcEntryTable tblz = { 0u, 0u, 0u, 0u };
		CHECK(ExcEnter(0x00001000u, 0xf072u, EXC_EXTERNAL, &tblz).pc
		      == EXC_PC_UNRESOLVED);

		/* 9e: SRR1.EE=1 at any deliverable MSR (the NK EXT body's
		 * punch-through guard panics on SRR1 bit 0x8000 clear; the delivery
		 * gate admits only EE=1, and SRR1 keeps the low 16 bits). */
		CHECK((te.srr1 & 0x8000u) != 0u);
	}

	/* --- Test 10: authentic guest-clock ownership needs paired evidence. --- */
	{
		GuestClockHandoffState s = {};
		CHECK(GuestClockHandoffObserve(&s, 1000000u, 100u, 10u, 20u, 30u, 0)
		      == GUEST_CLOCK_WAIT);
		/* Three simultaneous producers: 60 Unix + 50 MODE_68K + 60 guest.
		 * The signature-derived producer has been reached, while cadence is
		 * measured from Ticks minus both named host writers. */
		CHECK(GuestClockHandoffObserve(&s, 2000000u, 270u, 70u, 70u, 90u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&s, 3000000u, 440u, 130u, 120u, 150u, 0)
		      == GUEST_CLOCK_CLAIM);
		/* A live guest keeps the lease; two consecutive stopped intervals release
		 * it so the hardware rider can recover the clock. */
		CHECK(GuestClockHandoffObserve(&s, 4000000u, 500u, 130u, 120u, 150u, 1)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&s, 5000000u, 500u, 130u, 120u, 150u, 1)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&s, 6000000u, 500u, 130u, 120u, 150u, 1)
		      == GUEST_CLOCK_RELEASE);

		/* Delayed sampler wakeups are not cadence observations. They must break
		 * the miss chain rather than revoke a healthy guest's lease. */
		GuestClockHandoffState delayed = {};
		CHECK(GuestClockHandoffObserve(&delayed, 1000000u, 100u, 0u, 0u, 1u, 1)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&delayed, 2200000u, 172u, 0u, 0u, 1u, 1)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&delayed, 3400000u, 244u, 0u, 0u, 1u, 1)
		      == GUEST_CLOCK_WAIT);
		CHECK(delayed.missed == 0u);

		/* #1855: the recorded 58/62 split is 60.141664 Hz over two
		 * intervals. It must not restart a second writer alongside the guest. */
		GuestClockHandoffState jitter = {};
		CHECK(GuestClockHandoffObserve(&jitter, 78674939181ull, 671u, 241u, 0u, 1u, 1)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&jitter, 78675938800ull, 729u, 241u, 0u, 1u, 1)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&jitter, 78676934470ull, 791u, 241u, 0u, 1u, 1)
		      == GUEST_CLOCK_WAIT);
		CHECK(jitter.missed == 0u);
		/* Compensation must not retain a lease once the writer really stops. */
		CHECK(GuestClockHandoffObserve(&jitter, 78677934470ull, 791u, 241u, 0u, 1u, 1)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&jitter, 78678934470ull, 791u, 241u, 0u, 1u, 1)
		      == GUEST_CLOCK_RELEASE);

		/* Both orders and scaled guest time renew; host-writer contributions
		 * are subtracted before judging either the individual or paired rate. */
		for (uint32_t scale : {1u, 4u}) {
			for (uint32_t first : {58u, 62u}) {
				GuestClockHandoffState pair = {};
				uint32_t ticks = 1000u, host = 200u;
				CHECK(GuestClockHandoffObserveScaled(&pair, 1000000u, ticks, host, 0u, 1u, 1, scale)
				      == GUEST_CLOCK_WAIT);
				ticks += (first + 60u) * scale;
				host += 60u * scale;
				CHECK(GuestClockHandoffObserveScaled(&pair, 2000000u, ticks, host, 0u, 1u, 1, scale)
				      == GUEST_CLOCK_WAIT);
				ticks += (120u - first + 60u) * scale;
				host += 60u * scale;
				CHECK(GuestClockHandoffObserveScaled(&pair, 3000000u, ticks, host, 0u, 1u, 1, scale)
				      == GUEST_CLOCK_WAIT);
				CHECK(pair.missed == 0u);
			}
		}
		/* #1869: active off-rate production is not a stopped writer. Only zero
		 * residual permits release; the legacy control must reproduce its old
		 * decision. This is not an expansion of the acquisition/rate band. */
		for (uint32_t rate : {0u, 1u, 30u, 58u, 62u, 120u}) {
			GuestClockHandoffState wrong_rate = {};
			CHECK(GuestClockHandoffObserve(&wrong_rate, 1000000u, 100u, 0u, 0u, 1u, 1)
			      == GUEST_CLOCK_WAIT);
			CHECK(GuestClockHandoffObserve(&wrong_rate, 2000000u, 100u + rate, 0u, 0u, 1u, 1)
			      == GUEST_CLOCK_WAIT);
			CHECK(GuestClockHandoffObserve(&wrong_rate, 3000000u, 100u + 2u * rate, 0u, 0u, 1u, 1)
			      == (rate == 0u ? GUEST_CLOCK_RELEASE : GUEST_CLOCK_WAIT));
			GuestClockHandoffState legacy = {};
			GuestClockHandoffObserveScaled(&legacy, 1000000u, 100u, 0u, 0u, 1u, 1, 1u, false);
			GuestClockHandoffObserveScaled(&legacy, 2000000u, 100u + rate, 0u, 0u, 1u, 1, 1u, false);
			CHECK(GuestClockHandoffObserveScaled(&legacy, 3000000u, 100u + 2u * rate,
			      0u, 0u, 1u, 1, 1u, false) == GUEST_CLOCK_RELEASE);
		}
		/* Exact failing capture: 58 then 57 ticks caused a second full-rate
		 * writer to add 180 ticks. New renewal retains ownership; rollback
		 * reproduces RELEASE on the identical samples. */
		for (bool renew : {false, true}) {
			GuestClockHandoffState captured = {};
			GuestClockHandoffObserveScaled(&captured, 128656771570ull, 2684u, 301u, 0u, 1u, 1, 1u, renew);
			CHECK(GuestClockHandoffObserveScaled(&captured, 128657767401ull, 2742u, 301u, 0u, 1u, 1, 1u, renew)
			      == GUEST_CLOCK_WAIT);
			CHECK(GuestClockHandoffObserveScaled(&captured, 128658766455ull, 2799u, 301u, 0u, 1u, 1, 1u, renew)
			      == (renew ? GUEST_CLOCK_WAIT : GUEST_CLOCK_RELEASE));
		}
		/* Host contributions alone cannot renew an owned lease. One real
		 * residual breaks the stopped sequence, even below the acquisition
		 * rate; two later stopped intervals still recover, then two fresh
		 * full-cadence residuals are required for reacquisition. */
		for (uint32_t scale : {1u, 4u}) {
			GuestClockHandoffState restart = {};
			uint32_t ticks = 1000u, host = 100u;
			GuestClockHandoffObserveScaled(&restart, 1000000u, ticks, host, 0u, 1u, 1, scale);
			for (unsigned second = 2; second <= 5; ++second) {
				host += 60u * scale;
				ticks += 60u * scale + (second == 3 ? 1u : 0u);
				CHECK(GuestClockHandoffObserveScaled(&restart, second * 1000000u,
				      ticks, host, 0u, 1u, 1, scale)
				      == (second == 5 ? GUEST_CLOCK_RELEASE : GUEST_CLOCK_WAIT));
				CHECK(restart.missed == (second == 3 ? 0u : second == 5 ? 2u : 1u));
			}
			for (unsigned second = 6; second <= 7; ++second) {
				host += 60u * scale;
				ticks += 120u * scale;
				CHECK(GuestClockHandoffObserveScaled(&restart, second * 1000000u,
				      ticks, host, 0u, 1u, 0, scale)
				      == (second == 7 ? GUEST_CLOCK_CLAIM : GUEST_CLOCK_WAIT));
			}
		}
		GuestClockHandoffState no_claim = {};
		CHECK(GuestClockHandoffObserve(&no_claim, 1000000u, 100u, 0u, 0u, 1u, 0) == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&no_claim, 2000000u, 158u, 0u, 0u, 1u, 0) == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&no_claim, 3000000u, 220u, 0u, 0u, 1u, 0) == GUEST_CLOCK_WAIT);
		CHECK(no_claim.consecutive == 0u);
		/* Invalid elapsed time breaks a pending miss; do not join across it. */
		GuestClockHandoffState gap = {};
		CHECK(GuestClockHandoffObserve(&gap, 1000000u, 100u, 0u, 0u, 1u, 1) == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&gap, 2000000u, 100u, 0u, 0u, 1u, 1) == GUEST_CLOCK_WAIT);
		CHECK(gap.missed == 1u);
		CHECK(GuestClockHandoffObserve(&gap, 3500000u, 100u, 0u, 0u, 1u, 1) == GUEST_CLOCK_WAIT);
		CHECK(gap.missed == 0u);
		CHECK(GuestClockHandoffObserve(&gap, 4500000u, 100u, 0u, 0u, 1u, 1) == GUEST_CLOCK_WAIT);
		CHECK(gap.missed == 1u);
		CHECK(GuestClockHandoffObserve(&gap, 5500000u, 100u, 0u, 0u, 1u, 1) == GUEST_CLOCK_RELEASE);
		/* Unsigned tick wrap remains a small real delta, not a reset. */
		GuestClockHandoffState wrap = {};
		CHECK(GuestClockHandoffObserve(&wrap, 1000000u, 0xfffffff0u, 0u, 0u, 1u, 1) == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&wrap, 2000000u, 42u, 0u, 0u, 1u, 1) == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&wrap, 3000000u, 104u, 0u, 0u, 1u, 1) == GUEST_CLOCK_WAIT);
		CHECK(wrap.missed == 0u);

		/* #483 makes guest60 a one-shot reach latch. A fixed nonzero marker
		 * still permits ownership, while a fixed zero marker must fail closed. */
		GuestClockHandoffState one_shot = {};
		CHECK(GuestClockHandoffObserve(&one_shot, 1000000u, 100u, 10u, 20u, 1u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&one_shot, 2000000u, 270u, 70u, 70u, 1u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&one_shot, 3000000u, 440u, 130u, 120u, 1u, 0)
		      == GUEST_CLOCK_CLAIM);
		GuestClockHandoffState absent = {};
		CHECK(GuestClockHandoffObserve(&absent, 1000000u, 100u, 10u, 20u, 0u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&absent, 2000000u, 270u, 70u, 70u, 0u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(absent.consecutive == 0u);

		/* Guest-PC reach without a 60 Hz residual low-memory writer is not proof. */
		GuestClockHandoffState counterfeit = {};
		CHECK(GuestClockHandoffObserve(&counterfeit, 1000000u, 100u, 10u, 20u, 30u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&counterfeit, 2000000u, 210u, 70u, 70u, 90u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(counterfeit.consecutive == 0u);

		/* A bad residual-cadence interval breaks the consecutive chain. */
		GuestClockHandoffState bounded = {};
		CHECK(GuestClockHandoffObserve(&bounded, 1000000u, 100u, 10u, 20u, 30u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&bounded, 2000000u, 271u, 70u, 70u, 90u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(bounded.consecutive == 1u);
		CHECK(GuestClockHandoffObserve(&bounded, 3000000u, 445u, 130u, 120u, 150u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(bounded.consecutive == 0u);

		/* #1608: under NS_TIME_SCALE=4 guest time runs 4x host time. The host
		 * rider adds 4 per host tick (240/s) and the authentic guest writer, fed
		 * by scaled VBL events, adds 240/s as well. Cadence is judged in GUEST
		 * time, so a 240/host-s residual is 60 Hz and claims. */
		GuestClockHandoffState x4 = {};
		CHECK(GuestClockHandoffObserveScaled(&x4, 1000000u, 1000u, 0u, 0u, 1u, 0, 4u)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserveScaled(&x4, 2000000u, 1481u, 240u, 0u, 1u, 0, 4u)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserveScaled(&x4, 3000000u, 1962u, 480u, 0u, 1u, 0, 4u)
		      == GUEST_CLOCK_CLAIM);
		/* The same 240/s residual judged at scale 1 is 240 Hz: never ownership. */
		GuestClockHandoffState x4_unscaled = {};
		CHECK(GuestClockHandoffObserve(&x4_unscaled, 1000000u, 1000u, 0u, 0u, 1u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&x4_unscaled, 2000000u, 1481u, 240u, 0u, 1u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserve(&x4_unscaled, 3000000u, 1962u, 480u, 0u, 1u, 0)
		      == GUEST_CLOCK_WAIT);
		CHECK(x4_unscaled.consecutive == 0u);
		/* A producer still at 60 Hz of HOST time under x4 is 15 Hz of guest time:
		 * the window must refuse it rather than retire the host rider. */
		GuestClockHandoffState host_rate = {};
		CHECK(GuestClockHandoffObserveScaled(&host_rate, 1000000u, 1000u, 0u, 0u, 1u, 0, 4u)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserveScaled(&host_rate, 2000000u, 1300u, 240u, 0u, 1u, 0, 4u)
		      == GUEST_CLOCK_WAIT);
		CHECK(host_rate.consecutive == 0u);
		/* A guest lease under x4 is released when the guest writer stops. */
		CHECK(GuestClockHandoffObserveScaled(&x4, 4000000u, 2203u, 480u, 0u, 1u, 1, 4u)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserveScaled(&x4, 5000000u, 2203u, 480u, 0u, 1u, 1, 4u)
		      == GUEST_CLOCK_WAIT);
		CHECK(GuestClockHandoffObserveScaled(&x4, 6000000u, 2203u, 480u, 0u, 1u, 1, 4u)
		      == GUEST_CLOCK_RELEASE);
		/* Scale 1 and an out-of-range scale are the unscaled detector exactly. */
		GuestClockHandoffState one = {}, bad = {};
		const uint32_t hosts[] = {1000000u, 2000000u, 3000000u};
		const uint32_t tks[] = {100u, 270u, 440u};
		const uint32_t u60[] = {10u, 70u, 130u};
		const uint32_t k68[] = {20u, 70u, 120u};
		for (int i = 0; i < 3; i++) {
			const GuestClockHandoffResult a = GuestClockHandoffObserveScaled(
				&one, hosts[i], tks[i], u60[i], k68[i], 30u, 0, 1u);
			const GuestClockHandoffResult b = GuestClockHandoffObserveScaled(
				&bad, hosts[i], tks[i], u60[i], k68[i], 30u, 0, 0u);
			CHECK(a == b);
			CHECK(a == (i == 2 ? GUEST_CLOCK_CLAIM : GUEST_CLOCK_WAIT));
		}
	}

	/* --- Test 11: EXC_DATA_STORAGE is synchronous and restartable. --- */
	{
		const uint32_t fault_pc = 0x12345000u;
		ExcEntryTable tbl = {
			0x50412b1cu, 0x50314ac0u, 0x50314700u, 0x50314880u,
			0x50313a80u
		};

		ExcTransition td = ExcEnter(fault_pc, 0xf072u, EXC_DATA_STORAGE, &tbl);
		CHECK(td.srr0 == fault_pc);               /* retry the faulting instruction */
		CHECK(td.srr1 == 0x0000f072u);            /* masked MSR, no cause bits */
		CHECK((td.srr1 & 0x00020000u) == 0u);     /* PROGRAM trap bit must not leak */
		CHECK(td.msr == 0x00001040u);             /* common exception-entry law */
		CHECK(td.pc == tbl.data_storage_entry);

		/* Literal expectations keep this independent of the mask macros. */
		ExcTransition ts = ExcEnter(fault_pc, 0xffffffffu, EXC_DATA_STORAGE, &tbl);
		CHECK(ts.srr1 == 0x0200ffffu);
		CHECK(ts.msr == 0xfdfb10c9u);

		/* Append-only compatibility: older aggregate initializers fail closed. */
		ExcEntryTable legacy = {
			0x50412b1cu, 0x50314ac0u, 0x50314700u, 0x50314880u
		};
		CHECK(ExcEnter(fault_pc, 0xf072u, EXC_DATA_STORAGE, &legacy).pc
		      == EXC_PC_UNRESOLVED);

		uint32_t out_pc, out_msr;
		ExcRfi(td.srr0, td.srr1, td.msr, &out_pc, &out_msr);
		CHECK(out_pc == fault_pc);
		CHECK(out_msr == 0xf072u);
	}

	/* --- Test 12: exact MPC7400 instruction-storage composition. --- */
	{
		struct IsiCauseRow {
			ExcInstructionStorageCause cause;
			uint32_t cause_bit;
		};
		/* Literals are independent of the implementation switch. N, T, and G
		 * deliberately occupy separate rows so collapsing one semantic cause out
		 * of the public enum cannot leave this matrix accidentally green. */
		static const IsiCauseRow causes[] = {
			{ EXC_ISI_TRANSLATION_MISS,          0x40000000u },
			{ EXC_ISI_NO_EXECUTE,                0x10000000u },
			{ EXC_ISI_UNSUPPORTED_DIRECT_STORE,  0x10000000u },
			{ EXC_ISI_GUARDED,                   0x10000000u },
			{ EXC_ISI_PROTECTION,                0x08000000u }
		};
		const uint32_t fetch_ea = 0x12345000u;
		/* Synthetic pure-core endpoint: this test proves table selection, not a
		 * NanoKernel address or runtime vector-authority relationship. */
		const uint32_t isi_entry = 0x1234d940u;
		ExcEntryTable tbl = {
			0x50412b1cu, 0x50314ac0u, 0x50314700u, 0x50314880u,
			0x50313a80u, isi_entry
		};

		/* Exhaust all VEC/PMM/ILE/LE combinations for every admitted cause.
		 * ME/IP are held as unrelated preserved state; POW is absent because the
		 * existing 7400 transform intentionally cannot restore it. */
		for (unsigned ci = 0; ci < sizeof(causes) / sizeof(causes[0]); ++ci) {
			for (unsigned state = 0; state < 16; ++state) {
				const uint32_t interrupted_msr = 0x00001040u |
					((state & 1u) ? 0x02000000u : 0u) | /* VEC */
					((state & 2u) ? 0x00000004u : 0u) | /* PMM */
					((state & 4u) ? 0x00010000u : 0u) | /* ILE */
					((state & 8u) ? 0x00000001u : 0u);  /* LE */
				ExcTransition t = ExcEnter(
					fetch_ea, interrupted_msr, EXC_INSTRUCTION_STORAGE, &tbl);
				CHECK(t.srr0 == fetch_ea);
				CHECK(t.srr1 == (interrupted_msr & EXC_SRR1_KEEP_MASK));
				CHECK(t.pc == isi_entry);
				CHECK((t.msr & 0x00010000u) ==
				      (interrupted_msr & 0x00010000u));
				CHECK((t.msr & 1u) == ((state & 4u) ? 1u : 0u));

				uint32_t isi_srr1 = 0xdeadbeefu;
				CHECK(ExcInstructionStorageSyndrome(
					causes[ci].cause, interrupted_msr, &isi_srr1));
				CHECK(isi_srr1 ==
				      ((interrupted_msr & EXC_SRR1_KEEP_MASK) |
				       causes[ci].cause_bit));
				CHECK((isi_srr1 & 0x58000000u) == causes[ci].cause_bit);
				CHECK((isi_srr1 & 0x00200000u) == 0u);

				/* The cause is exception metadata, not an MSR field. rfi ignores it,
				 * restores the exact interrupted state, and retries the failed EA. */
				t.srr1 = isi_srr1;
				uint32_t out_pc = 0u, out_msr = 0u;
				ExcRfi(t.srr0, t.srr1, t.msr, &out_pc, &out_msr);
				CHECK(out_pc == fetch_ea);
				CHECK(out_msr == interrupted_msr);
			}
		}

		/* ExcEnter never guesses a cause: it supplies only the common masked MSR
		 * image. The validated composer is the sole pure cause classifier. */
		ExcTransition base = ExcEnter(
			fetch_ea, 0xffffffffu, EXC_INSTRUCTION_STORAGE, &tbl);
		CHECK(base.srr1 == 0x0200ffffu);
		CHECK((base.srr1 & 0x58000000u) == 0u);

		/* Invalid causes and a null destination fail closed. A failed call cannot
		 * overwrite a prior word with a valid-looking zero or masked MSR image. */
		uint32_t poison = 0xdeadbeefu;
		CHECK(!ExcInstructionStorageSyndrome(
			(ExcInstructionStorageCause)-1, 0xffffffffu, &poison));
		CHECK(poison == 0xdeadbeefu);
		CHECK(!ExcInstructionStorageSyndrome(
			(ExcInstructionStorageCause)99, 0xffffffffu, &poison));
		CHECK(poison == 0xdeadbeefu);
		CHECK(!ExcInstructionStorageSyndrome(
			EXC_ISI_TRANSLATION_MISS, 0xffffffffu, NULL));

		/* Append-only table compatibility: pre-ISI initializers leave the endpoint
		 * zero, so a caller cannot fall through to DSI or another handler. */
		ExcEntryTable legacy = {
			0x50412b1cu, 0x50314ac0u, 0x50314700u, 0x50314880u,
			0x50313a80u
		};
		CHECK(ExcEnter(fetch_ea, 0xf072u, EXC_INSTRUCTION_STORAGE, &legacy).pc
		      == EXC_PC_UNRESOLVED);
	}

	/* --- Alignment (0x600), appended for the MSR[LE] model (PPC-LE-MODE.md) --- */
	{
		/* Physical vector, IP-selected like F20. */
		CHECK(ExcAlignmentVectorPC(0x00000000u) == 0x00000600u);
		CHECK(ExcAlignmentVectorPC(0x0000f073u) == 0xfff00600u);  /* IP=1 */
		CHECK(ExcAlignmentVectorPC(0x00003033u) == 0x00000600u);  /* IP=0, LE=1 */

		ExcEntryTable tbl = {};
		tbl.alignment_entry = 0x00000600u;
		tbl.data_storage_entry = 0x00000300u;   /* anti-vacuity: must not be chosen */
		/* Interrupted LE code with ILE=0: the handler runs BE, SRR1 keeps LE=1 so rfi
		 * returns to LE, and SRR0 is the faulting instruction (not +4). */
		const uint32_t le_msr = 0x02003033u;
		ExcTransition t = ExcEnter(0x10004010u, le_msr, EXC_ALIGNMENT, &tbl);
		CHECK(t.pc == 0x00000600u);
		CHECK(t.srr0 == 0x10004010u);
		CHECK(t.srr1 == (le_msr & EXC_SRR1_KEEP_MASK));
		CHECK((t.srr1 & 0xffff0000u & ~0x02000000u) == 0u);    /* no cause bits */
		CHECK((t.msr & 1u) == 0u);
		CHECK((t.msr & 0x30u) == 0u);                          /* IR/DR cleared */
		uint32_t back_pc = 0, back_msr = 0;
		ExcRfi(t.srr0, t.srr1, t.msr, &back_pc, &back_msr);
		CHECK(back_pc == 0x10004010u);
		CHECK(back_msr == le_msr);
		/* ILE=1 selects an LE handler. */
		t = ExcEnter(0x10004010u, le_msr | 0x00010000u, EXC_ALIGNMENT, &tbl);
		CHECK((t.msr & 1u) == 1u);
		/* Append-only: a table built before the field exists leaves it unresolved. */
		ExcEntryTable legacy = {
			0x50412b1cu, 0x50314ac0u, 0x50314700u, 0x50314880u,
			0x50313a80u, 0x50313b00u, 0x00000f20u
		};
		CHECK(ExcEnter(0x10004010u, le_msr, EXC_ALIGNMENT, &legacy).pc
		      == EXC_PC_UNRESOLVED);

		/* DSISR (PEM Table 6-14). Expected words are hand-derived, and cross-checked
		 * against the Linux aligninfo index ((dsisr >> 10) & 0x7f): lmw = 7,
		 * stmw = 23, lwarx = 0, lswx = 40, stswi = 43, lfd = 9. */
		using namespace ppc_encode;
		constexpr uint32_t lmw = dform(46, 3, 4, 8);
		constexpr uint32_t stmw = dform(47, 3, 4, 8);
		constexpr uint32_t lfd = dform(50, 1, 9, 2);
		constexpr uint32_t lwarx = primary(31) | rt(3) | ra(4) | (5u << 11) | xo10(20);
		constexpr uint32_t lswx = primary(31) | rt(5) | ra(6) | (7u << 11) | xo10(533);
		constexpr uint32_t stswi = primary(31) | rt(5) | ra(6) | (4u << 11) | xo10(725);
		CHECK(ExcAlignmentSyndrome(lmw) == 0x00001c64u);  /* lmw r3,8(r4) */
		CHECK(ExcAlignmentSyndrome(stmw) == 0x00005c64u);  /* stmw r3,8(r4) */
		CHECK(ExcAlignmentSyndrome(lwarx) == 0x00000064u);  /* lwarx r3,r4,r5 */
		CHECK(ExcAlignmentSyndrome(lswx) == 0x0000a0a6u);  /* lswx r5,r6,r7 */
		CHECK(ExcAlignmentSyndrome(stswi) == 0x0000aca6u);  /* stswi r5,r6,4 */
		CHECK(ExcAlignmentSyndrome(lfd) == 0x00002429u);  /* lfd f1,2(r9) */
		CHECK(((ExcAlignmentSyndrome(lmw) >> 10) & 0x7fu) == 7u);
		CHECK(((ExcAlignmentSyndrome(stmw) >> 10) & 0x7fu) == 23u);
		CHECK(((ExcAlignmentSyndrome(lswx) >> 10) & 0x7fu) == 40u);
		CHECK(((ExcAlignmentSyndrome(stswi) >> 10) & 0x7fu) == 43u);
		CHECK(((ExcAlignmentSyndrome(lfd) >> 10) & 0x7fu) == 9u);
		/* Bits 0-14 are never set, for any word. */
		for (uint32_t w = 0; w < 0x100000u; ++w) {
			const uint32_t insn = (w << 12) ^ (w * 0x9e3779b9u);
			if ((ExcAlignmentSyndrome(insn) & 0xfffe0000u) != 0u) {
				CHECK(false);
			}
		}
		n_pass++;
	}

	printf("RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
