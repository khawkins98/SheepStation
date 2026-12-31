/* #334 E0: two register banks take turns in one CPU object (NS_TEST_BANK_SWAP=1).
 * Asset-free: no guest, ROM or media. Run by jit-test/run-register-bank-swap.py.
 *
 * WHY: "two CPUs on one host thread" needs one thing to be true before anything else is worth
 * building: a program stopped at an arbitrary block boundary, with another program run in its
 * place, must finish exactly as if it had never been stopped. This checks that with the real
 * dispatcher, the real compiled code and real page tables.
 *
 * Two loops use the same virtual pages, but each bank sends them to its own physical frames:
 *   loop 0  integer, carry and compare, with a double sum rounded to nearest
 *   loop 1  AltiVec (with saturation), a call, and a double sum rounded toward zero
 * Both keep state live across block boundaries (CA, CR, LR) that a wrong swap would damage.
 *
 *   pair     loop 0 and loop 1, swapped every N work units; the banks differ in their segment
 *            registers. Registers and both sets of frames must equal the solo runs. After each
 *            swap the memory-management code must hold the new bank's SRs, BATs, SDR1 and MSR,
 *            and a re-check of the compiled arena alias must be pending only if a BAT or SDR1
 *            changed. The solo runs use neither the swap nor the work counter, so they are
 *            independent of what is under test.
 *   pair-bat, pair-table   the same, but only a DBAT, or only SDR1 (a second page table),
 *            separates the banks' memory.
 *   bytes    no code runs: every byte of a bank moves, except the ones that must not. This is
 *            the check for registers the loops and the lists in this file leave out.
 *   refuse-* no code runs: a swap that is not allowed returns false and changes nothing.
 *   shared   both banks increment one counter in shared memory with lwarx/stwcx. The two
 *            instructions are in different blocks, so a turn can end between them; `split`
 *            counts the turns that did. The counter must equal the sum of both loops.
 *
 * Controls, which must give a WRONG answer (the runner requires it):
 *   no-flush          the swap keeps cached translations
 *   keep-reservation  the swap restores the reservation instead of clearing it
 *   short-turn        one unit per turn is shorter than one lwarx/stwcx. loop: no progress
 *
 * A turn is measured in the NS_VIRT_TICK work counter: one unit per executed block body
 * (ns_virt_tick.h). The fixture arms the counter itself, so nothing here needs or changes the
 * 60 Hz tick.
 *
 * Says nothing about interrupts, devices, IR=1 fetch, a guest OS, or two host threads. */
extern "C" void ns_xlate_jit_test_counts(uint64_t out[4]);   /* miss, fill, keep, slow */
extern "C" uint32_t ns_xlate_jit_test_flush_pending(void);
extern "C" void ns_xlate_request_jit_flush(uint32_t level);  /* 0 withdraws */

namespace ns_bank_swap {

enum { PAGES = 8, BANKS = 2 };
static const uint32 EA_DATA   = 0x10100000u;   /* both loops */
static const uint32 EA_SHARED = 0x10200000u;   /* the counter */
static const uint32 PA_SHARED = 0x00500000u;
static const uint32 PA_DATA[BANKS] = { 0x00300000u, 0x00400000u };
static const uint32 VSID[BANKS]    = { 0x00123456u, 0x000abcdeu };
/* What sends the two banks to different frames. Everything else that maps memory is equal. */
enum Maps { BY_SEGMENT, BY_BAT, BY_TABLE };
static const uint32 VSID_UNMAPPED = 0x00077777u;   /* BY_BAT: in no page table */
static const uint32 VSID_BOTH     = 0x00055555u;   /* BY_TABLE: one VSID, a frame per table */
static const uint32 SDR1[BANKS]   = { NS_TEST_DATA_MMU_SDR1, 0x00e00000u };
/* VEC, FP, DR; IR=0, EE=0, PR=0. RI differs: it has no effect here, but shows that MSR moves. */
static const uint32 MSR_RUN[BANKS] = { 0x02002010u, 0x02002012u };
/* Enough blocks that a turn of 1,000,000 units still ends inside both loops. */
static const uint32 PAIR_ITERATIONS[BANKS]   = { 900000u, 700000u };
static const uint32 SHARED_ITERATIONS[BANKS] = { 700000u, 600000u };
static const uint32 MAPS_ITERATIONS[BANKS]   = { 225000u, 175000u };   /* pair-bat, pair-table */
/* short-turn never finishes by design, so it stops here. */
static const uint64 SHORT_TURN_CAP = 20000u;

struct Fixture {
	sheepshaver_cpu *cpu;
	powerpc_registers *live;     /* the registers the engine runs on */
	uint8 *ram, *low;
	uint32 ram_base;

	Maps maps;
	const uint32 *iterations;    /* of the pair loops */

	/* one run */
	powerpc_registers *parked;   /* the bank that is not running */
	int running;
	bool other_finished, flush, keep_reservation, aborted;
	uint32 kept_valid[BANKS], kept_addr[BANKS];
	uint64 turn_units, turn_cap, turns, split, deferred, stale_mmu, bad_recheck;
};
static Fixture *s_fx = NULL;

static uint32 xform(uint32 op, uint32 t, uint32 a, uint32 b, uint32 xo)
{
	return ppc_encode::primary(op) | ppc_encode::rt(t) | ppc_encode::ra(a) | ppc_encode::rb(b) | (xo << 1);
}
static uint32 vform(uint32 t, uint32 a, uint32 b, uint32 xo)
{
	return ppc_encode::primary(4) | ppc_encode::rt(t) | ppc_encode::ra(a) | ppc_encode::rb(b) | xo;
}
static uint32 rlwinm(uint32 a, uint32 s, uint32 sh, uint32 mb, uint32 me)
{
	return ppc_encode::dform(21, s, a, (int32)((sh << 11) | (mb << 6) | (me << 1)));
}
static uint32 bc(uint32 bo, uint32 bi, int32 words) { return ppc_encode::dform(16, bo, bi, words * 4); }
static const uint32 BDNZ = 16, IF_TRUE = 12, IF_FALSE = 4;
static uint32 bdnz(int32 words) { return bc(BDNZ, 0, words); }

struct Code {
	uint8 *host;
	uint32 pc;
	int n;
	int put(uint32 word) { ns_test_data_mmu_store_be32(host + 4 * n, word); return n++; }
	void patch(int at, uint32 word) { ns_test_data_mmu_store_be32(host + 4 * at, word); }
};

/* r4 = EA_DATA, r6 = offset, CTR = iterations; f1 is added to f2 every time round. */
static uint32 write_loop0(Fixture &f)
{
	Code c = { f.ram + 0x4000u, f.ram_base + 0x4000u, 0 };
	const int top = c.put(xform(31, 5, 4, 6, 23));         /* lwzx  r5,r4,r6 */
	c.put(xform(31, 8, 8, 5, 10));                         /* addc  r8,r8,r5     sets CA */
	c.put(xform(31, 7, 7, 5, 316));                        /* xor   r7,r7,r5 */
	c.put(rlwinm(7, 7, 7, 0, 31));                         /* rotlwi r7,r7,7 */
	c.put(ppc_encode::dform(28, 7, 0, 1));                 /* andi. r0,r7,1 */
	c.put(bc(IF_TRUE, 2, 2));                              /* beq   +2           ends a block */
	c.put(ppc_encode::addi(10, 10, 1));
	c.put(xform(31, 9, 9, 7, 138));                        /* adde  r9,r9,r7     CA from before */
	c.put(xform(31, 9, 4, 6, 151));                        /* stwx  r9,r4,r6 */
	c.put(xform(63, 2, 2, 1, 21));                         /* fadd  f2,f2,f1 */
	c.put(ppc_encode::addi(6, 6, 68));
	c.put(rlwinm(6, 6, 0, 17, 29));                        /* stay inside 8 pages */
	c.put(bdnz(top - c.n));
	c.put(POWERPC_EXEC_RETURN);
	return c.pc;
}

/* As loop 0, plus r11 = a second offset and r12 = a count. */
static uint32 write_loop1(Fixture &f)
{
	Code c = { f.ram + 0x5000u, f.ram_base + 0x5000u, 0 };
	const int top = c.put(xform(31, 1, 4, 6, 103));        /* lvx      v1,r4,r6 */
	c.put(vform(2, 2, 1, 640));                            /* vadduws  v2,v2,v1  sets SAT */
	c.put(vform(3, 3, 2, 1220));                           /* vxor     v3,v3,v2 */
	c.put(xform(31, 3, 4, 6, 231));                        /* stvx     v3,r4,r6 */
	const int call = c.put(0);
	c.put(xform(63, 2, 2, 1, 21));                         /* fadd     f2,f2,f1 */
	c.put(xform(31, 2, 4, 11, 727));                       /* stfdx    f2,r4,r11 */
	c.put(ppc_encode::addi(6, 6, 0x130));
	c.put(rlwinm(6, 6, 0, 17, 27));
	c.put(ppc_encode::addi(11, 11, 0x58));
	c.put(rlwinm(11, 11, 0, 17, 28));
	c.put(ppc_encode::cmpwi(7, 6, 0x4000));
	c.put(bc(IF_TRUE, 4 * 7 + 1, 2));                      /* bgt cr7,+2 */
	c.put(ppc_encode::addi(12, 12, 3));
	c.put(bdnz(top - c.n));
	c.put(POWERPC_EXEC_RETURN);
	c.patch(call, ppc_encode::b((c.n - call) * 4) | 1u);   /* bl sub */
	c.put(xform(31, 8, 8, 6, 10));                         /* sub: addc r8,r8,r6 */
	c.put(ppc_encode::blr());
	return c.pc;
}

/* r4 = EA_SHARED, LR = the stwcx. (set by the caller). The JIT compiles straight through a
 * conditional branch, and an lwarx/stwcx. pair in one block can never be split by a turn. An
 * indirect branch always ends the block. */
static uint32 write_shared(Fixture &f, uint32 *stwcx_pc)
{
	Code c = { f.ram + 0x6000u, f.ram_base + 0x6000u, 0 };
	const int retry = c.put(xform(31, 5, 0, 4, 20));       /* lwarx  r5,0,r4 */
	c.put(ppc_encode::addi(5, 5, 1));
	c.put(ppc_encode::blr());
	*stwcx_pc = c.pc + 4u * c.n;
	c.put(xform(31, 5, 0, 4, 150) | 1u);                   /* stwcx. r5,0,r4 */
	c.put(bc(IF_FALSE, 2, retry - c.n));                   /* bne-   retry */
	c.put(bdnz(retry - c.n));
	c.put(POWERPC_EXEC_RETURN);
	return c.pc;
}

/* R and C are already set, so the walk never writes a PTE. */
static bool map_page(Fixture &f, uint32 sdr1, uint32 vsid, uint32 ea, uint32 pa)
{
	const uint32 page = (ea >> 12) & 0xffffu;
	const uint32 pteg = ns_test_data_mmu_pteg(vsid, page, sdr1);
	for (uint32 slot = 0; slot < 8; ++slot) {
		uint8 *pte = f.low + pteg + slot * 8u;
		if (ns_test_data_mmu_load_be32(pte) != 0)
			continue;
		ns_test_data_mmu_store_be32(pte, 0x80000000u | (vsid << 7) | ((page >> 10) & 0x3fu));
		ns_test_data_mmu_store_be32(pte + 4, (pa & 0xfffff000u) | 0x182u);   /* R, C, PP=2 */
		return true;
	}
	return false;
}

static void seed_memory(Fixture &f)
{
	for (int b = 0; b < BANKS; ++b)
		for (uint32 i = 0; i < PAGES * 0x1000u; i += 4)
			ns_test_data_mmu_store_be32(f.low + PA_DATA[b] + i, (i + 1u) * (b ? 0x9e3779b1u : 0x85ebca6bu));
	ns_test_data_mmu_store_be32(f.low + PA_SHARED, 0u);
	/* Untranslated accesses would land here (the same addresses, taken as RAM). */
	memset(f.ram + (EA_DATA - f.ram_base), 0, EA_SHARED + 0x1000u - EA_DATA);
}

static double as_double(uint64 bits) { double d; memcpy(&d, &bits, sizeof d); return d; }

static void init_bank(Fixture &f, powerpc_registers &r, int b, uint32 pc, uint32 r4, uint32 iterations)
{
	const uint32 tag = b ? 0xb1b10000u : 0xa0a00000u;
	memset((void *)&r, 0, offsetof(powerpc_registers, spcflags));
	memset((uint8 *)&r + offsetof(powerpc_registers, reserve_valid), 0,
	       offsetof(powerpc_registers, ras_top) - offsetof(powerpc_registers, reserve_valid));
	memset((uint8 *)&r + offsetof(powerpc_registers, thrm1), 0,
	       sizeof(powerpc_registers) - offsetof(powerpc_registers, thrm1));
	for (uint32 i = 0; i < 32; ++i) {
		r.gpr[i] = tag | (0x100u + i);
		r.fpr[i].j = ((uint64)(tag | (0x200u + i)) << 32) | i;
		for (int w = 0; w < 4; ++w)
			r.vr[i].w[w] = tag | (0x300u + i * 4u + w);
	}
	for (uint32 i = 0; i < 32; ++i)
		r.gpr_hi[i] = tag | (0x800u + i);
	r.gpr[1] = f.ram_base + 0x00f00000u;
	r.gpr[4] = r4;
	r.gpr[6] = 0;
	r.gpr[8] = r.gpr[9] = r.gpr[10] = r.gpr[12] = 0;
	r.gpr[11] = 0x800u;
	r.fpr[1].d = as_double(b ? 0x3fb999999999999aull : 0x3fd5555555555555ull);   /* 0.1, 1/3 */
	r.fpr[2].d = 0.0;
	for (int w = 0; w < 4; ++w)
		r.vr[2].w[w] = 0;
	r.cr.set(b ? 0x00000421u : 0x00000812u);
	r.xer.set(b ? 0x80005503u : 0x4000aa11u);  /* SO or OV, compare byte, byte count */
	r.vscr.set(b ? 0x00010000u : 0u);          /* NJ */
	r.fpscr = b ? 1u : 0u;                     /* RN: toward zero, nearest */
	r.lr = tag | 0x40cu;
	r.ctr = iterations;
	r.pc = pc;
	r.vrsave = tag | 0x500u;
	r.sprg[0] = NS_TEST_DATA_MMU_KDP - b * 0x1000u;
	r.sprg[1] = tag | 0x601u;
	r.sprg[2] = tag | 0x602u;
	r.sprg[3] = NS_TEST_DATA_MMU_TABLE - b * 0x1000u;
	r.srr0 = tag | 0x700u;
	r.srr1 = tag | 0x710u;
	r.dsisr = tag | 0x720u;
	r.dar = tag | 0x730u;
	r.hid0 = tag | 0x740u;
	r.sdr1 = SDR1[f.maps == BY_TABLE ? b : 0];
	for (uint32 i = 0; i < 16; ++i) {
		r.sr[i] = 0x40000000u | ((b ? 0x00500000u : 0x00600000u) + i);
		r.high_bat[i] = tag | (0x900u + i);    /* stored only */
	}
	r.sr[EA_DATA >> 28] = 0x40000000u | (f.maps == BY_BAT ? VSID_UNMAPPED : f.maps == BY_TABLE ? VSID_BOTH : VSID[b]);
	if (f.maps == BY_BAT) {
		for (uint32 i = 0; i < 16; i += 2) {   /* not valid (Vs = Vp = 0), but different */
			r.bat[i] = (0x20000000u + (i << 24)) | (b ? 0x1cu : 0x3cu);
			r.bat[i + 1] = (b ? 0x00200000u : 0x00400000u) | 2u;
		}
		r.bat[8] = EA_DATA | 3u;               /* DBAT0: 128 KB, Vs, Vp */
		r.bat[9] = PA_DATA[b] | 2u;            /* read and write */
	}
	r.msr = MSR_RUN[b];
	/* Thresholds and an interval. No valid or enable bit, so nothing samples. */
	r.thrm1 = tag & 0x3f800000u;
	r.thrm2 = (tag >> 1) & 0x3f800000u;
	r.thrm3 = b ? 0x1000u : 0x0800u;
	r.tau_sample_start_tb[0] = tag | 0xa00u;
	r.tau_sample_start_tb[1] = tag | 0xa01u;
}

/* Names the first register that differs, or returns NULL. The reservation and the
 * return-address ring do not survive a turn by design; spcflags belong to the host object. */
static const char *bank_difference(const powerpc_registers &x, const powerpc_registers &y)
{
#define BANK_FIELD(field) if (memcmp(&x.field, &y.field, sizeof x.field) != 0) return #field;
	BANK_FIELD(gpr) BANK_FIELD(gpr_hi) BANK_FIELD(fpr) BANK_FIELD(vr) BANK_FIELD(xer)
	BANK_FIELD(vrsave) BANK_FIELD(fpscr) BANK_FIELD(lr) BANK_FIELD(ctr) BANK_FIELD(pc)
	BANK_FIELD(sprg) BANK_FIELD(sdr1) BANK_FIELD(bat) BANK_FIELD(high_bat) BANK_FIELD(srr0)
	BANK_FIELD(srr1) BANK_FIELD(sr) BANK_FIELD(msr) BANK_FIELD(dsisr) BANK_FIELD(dar)
	BANK_FIELD(hid0) BANK_FIELD(thrm1) BANK_FIELD(thrm2) BANK_FIELD(thrm3)
	BANK_FIELD(tau_sample_start_tb)
#undef BANK_FIELD
	if (x.cr.get() != y.cr.get()) return "cr";
	if (x.vscr.get() != y.vscr.get()) return "vscr";
	return NULL;
}

/* The memory-management code keeps its own copy of these registers. The loops above read guest
 * memory through the live registers instead, so a copy left behind would not change their
 * result: compare it directly. */
static bool mmu_copy_matches(const powerpc_registers &r)
{
	paged_mmu_arch_state_t copy;
	return pml_live_try_arch_state(&copy) && copy.sdr1 == r.sdr1 && copy.msr == r.msr &&
	       memcmp(copy.sr, r.sr, sizeof copy.sr) == 0 && memcmp(copy.bat, r.bat, sizeof copy.bat) == 0;
}

/* The swap under test, with the two checks that need nothing but registers. */
static bool swap_and_check(Fixture &f, powerpc_cpu *cpu, bool flush)
{
	const bool maps_differ = f.live->sdr1 != f.parked->sdr1 ||
	                         memcmp(f.live->bat, f.parked->bat, sizeof f.live->bat) != 0;
	/* Only an IR=1 dispatch answers a re-check request, and nothing here runs with IR=1. */
	ns_xlate_request_jit_flush(0u);
	if (!cpu->swap_register_bank(f.parked, flush))
		return false;
	f.stale_mmu += !mmu_copy_matches(*f.live);
	f.bad_recheck += flush && (ns_xlate_jit_test_flush_pending() != 0) != maps_differ;
	return true;
}

/* The end of a turn, called by check_spcflags() between two blocks. */
static void turn_hook(powerpc_cpu *cpu)
{
	Fixture &f = *s_fx;
	ns_virt_tick_rt *t = ns_virt_tick_state();
	if (f.other_finished) {
		t->deadline = UINT64_MAX;
		return;
	}
	if (++f.turns > f.turn_cap) {
		f.aborted = true;
		t->deadline = UINT64_MAX;
		f.cpu->request_exec_return();
		return;
	}
	const uint32 valid = f.live->reserve_valid, addr = f.live->reserve_addr;
	if (!swap_and_check(f, cpu, f.flush)) {
		++f.deferred;
		t->deadline = t->work + 1;   /* not a safe point: the next block */
		return;
	}
	f.split += valid != 0;
	f.kept_valid[f.running] = valid;
	f.kept_addr[f.running] = addr;
	f.running ^= 1;
	if (f.keep_reservation) {
		f.live->reserve_valid = f.kept_valid[f.running];
		f.live->reserve_addr = f.kept_addr[f.running];
	}
	t->deadline = t->work + f.turn_units;
}

static void drop_code(Fixture &f)
{
	f.cpu->invalidate_cache();
#if defined(__aarch64__) && defined(USE_AARCH64_JIT)
	ppc_jit_aarch64_flush();
#endif
}

/* One bank alone: loaded field by field, no swap, no hook, no work counter. */
static void run_solo(Fixture &f, int b, uint32 pc, powerpc_registers &end)
{
	drop_code(f);
	init_bank(f, *f.live, b, pc, EA_DATA, f.iterations[b]);
	for (uint32 i = 0; i < 16; ++i) {
		pml_live_notify_sr(i, f.live->sr[i]);
		pml_live_notify_bat(528u + i, f.live->bat[i]);
	}
	pml_live_notify_sdr1(f.live->sdr1);
	f.cpu->set_msr_for_test(MSR_RUN[b]);
	ns_xlate_flush("mtsr");              /* all translations; no IR=1 code exists to re-check */
	f.cpu->execute(pc);
	memcpy((void *)&end, (const void *)f.live, sizeof end);
}

/* Both banks, `units` per turn. end[b] receives the registers bank b finished with. */
static bool run_swapped(Fixture &f, powerpc_registers start[BANKS], powerpc_registers end[BANKS],
                        uint64 units, uint64 cap, bool flush, bool keep_reservation)
{
	drop_code(f);
	memcpy((void *)end, (const void *)start, sizeof(powerpc_registers) * BANKS);
	f.parked = &end[0];
	f.running = 0;
	f.other_finished = f.aborted = false;
	f.flush = flush;
	f.keep_reservation = keep_reservation;
	memset(f.kept_valid, 0, sizeof f.kept_valid);
	f.turn_units = units;
	f.turn_cap = cap;
	f.turns = f.split = f.deferred = f.stale_mmu = f.bad_recheck = 0;

	/* Bank 0 goes live; its slot now holds what was live before and is refilled below. */
	if (!swap_and_check(f, f.cpu, true))
		return false;
	f.parked = &end[1];
	ns_virt_tick_rt *t = ns_virt_tick_state();
	t->deadline = t->work + units;
	t->armed = t->counting = 1;          /* before the first compile: the JIT emits the count */
	powerpc_cpu::set_bank_turn_hook(turn_hook);
	f.cpu->execute(f.live->pc);
	bool ok = !f.aborted;
	if (ok) {
		/* One bank reached its end. Run the other to its end without turns. */
		f.other_finished = true;
		const int first = f.running;
		ok = swap_and_check(f, f.cpu, true);
		if (ok) {
			f.running ^= 1;
			f.cpu->execute(f.live->pc);
			/* f.parked is end[1] and now holds the bank that finished first. */
			if (first == 0) {
				memcpy((void *)&end[0], (const void *)&end[1], sizeof end[0]);
				memcpy((void *)&end[1], (const void *)f.live, sizeof end[1]);
			} else {
				memcpy((void *)&end[0], (const void *)f.live, sizeof end[0]);
			}
		}
	}
	powerpc_cpu::set_bank_turn_hook(NULL);
	t->armed = t->counting = 0;
	t->deadline = UINT64_MAX;
	return ok;
}

static bool memory_equal(Fixture &f, const uint8 *want)
{
	for (int b = 0; b < BANKS; ++b)
		if (memcmp(f.low + PA_DATA[b], want + b * PAGES * 0x1000u, PAGES * 0x1000u) != 0)
			return false;
	return true;
}

static bool flat_untouched(Fixture &f)
{
	const uint8 *p = f.ram + (EA_DATA - f.ram_base);
	for (uint32 i = 0; i < EA_SHARED + 0x1000u - EA_DATA; ++i)
		if (p[i])
			return false;
	return true;
}

/* Fills every byte of a bank, with a real MSR because the swap acts on that one. */
static void fill_bank(powerpc_registers &r, uint8 salt, uint32 msr)
{
	for (size_t i = 0; i < sizeof r; ++i)
		((uint8 *)&r)[i] = (uint8)(salt ^ (i * 31u) ^ (i >> 8));
	r.msr = msr;
}

/* Puts back what belongs to the host object: its stop flags and its return-address stack. */
static void keep_host_state(powerpc_registers &r, const powerpc_registers &from)
{
	memcpy((void *)&r.spcflags, (const void *)&from.spcflags, sizeof r.spcflags);
	r.ras_top = from.ras_top;
	memcpy(r.ras_ring, from.ras_ring, sizeof r.ras_ring);
}

/* `bytes` and `refuse-*`: see the top of the file. s[] is scratch. */
static bool check_without_code(Fixture &f, powerpc_registers s[4])
{
	powerpc_registers &bank = s[0], &live_before = s[1], &bank_before = s[2], &want = s[3];
	auto snapshot = [&] {
		memcpy((void *)&live_before, (const void *)f.live, sizeof live_before);
		memcpy((void *)&bank_before, (const void *)&bank, sizeof bank_before);
	};
	auto same = [](const powerpc_registers &x, const powerpc_registers &y) {
		return memcmp((const void *)&x, (const void *)&y, sizeof x) == 0;
	};

	fill_bank(want, 0x5a, MSR_RUN[0]);
	keep_host_state(want, *f.live);
	memcpy((void *)f.live, (const void *)&want, sizeof want);
	f.live->ras_top = 3;                 /* the swap must empty the return-address stack */
	fill_bank(bank, 0xa5, MSR_RUN[1]);
	snapshot();
	f.parked = &bank;
	f.stale_mmu = f.bad_recheck = 0;
	const bool swapped = swap_and_check(f, f.cpu, true);
	memcpy((void *)&want, (const void *)&bank_before, sizeof want);
	keep_host_state(want, *f.live);      /* the flags may gain a wake bit */
	want.ras_top = 0;
	want.reserve_valid = 0;
	const bool live_ok = same(*f.live, want) &&
		memcmp(f.live->ras_ring, live_before.ras_ring, sizeof live_before.ras_ring) == 0;
	memcpy((void *)&want, (const void *)&live_before, sizeof want);
	keep_host_state(want, bank_before);
	const bool bank_ok = same(bank, want);
	bool ok = swapped && live_ok && bank_ok && f.stale_mmu == 0 && f.bad_recheck == 0;
	fprintf(stderr, "[BANK-SWAP] bytes n=0 exact=%d swapped=%d live=%d bank=%d stale_mmu=%llu bad_recheck=%llu\n",
	        ok, swapped, live_ok, bank_ok, (unsigned long long)f.stale_mmu, (unsigned long long)f.bad_recheck);

	auto refuse = [&](const char *what, int depth, void (*arm)(Fixture &), void (*disarm)(Fixture &)) {
		ns_xlate_request_jit_flush(0u);
		arm(f);
		snapshot();
		paged_mmu_arch_state_t mmu_before = {}, mmu_after = {};
		pml_live_try_arch_state(&mmu_before);
		bool accepted = true;
		f.cpu->test_run_at_depth(depth, [&] { accepted = f.cpu->swap_register_bank(&bank); });
		pml_live_try_arch_state(&mmu_after);
		const bool unchanged = same(*f.live, live_before) && same(bank, bank_before) &&
			memcmp(&mmu_before, &mmu_after, sizeof mmu_before) == 0 && ns_xlate_jit_test_flush_pending() == 0;
		disarm(f);
		fprintf(stderr, "[BANK-SWAP] %s n=%d exact=%d refused=%d unchanged=%d\n", what, depth,
		        !accepted && unchanged, !accepted, unchanged);
		ok = ok && !accepted && unchanged;
	};
	auto nothing = [](Fixture &) {};
	refuse("refuse-nested", 2, nothing, nothing);
	refuse("refuse-msr-poll", 1, [](Fixture &x) { x.cpu->test_set_exact_msr_poll_pending(true); },
	       [](Fixture &x) { x.cpu->test_set_exact_msr_poll_pending(false); });
	refuse("refuse-exec-return", 1, [](Fixture &x) { x.live->spcflags.set(SPCFLAG_CPU_EXEC_RETURN); },
	       [](Fixture &x) { x.live->spcflags.clear(SPCFLAG_CPU_EXEC_RETURN); });
	refuse("refuse-unwind", 1, [](Fixture &x) { x.live->spcflags.set(SPCFLAG_CPU_TERMINAL_UNWIND); },
	       [](Fixture &x) { x.live->spcflags.clear(SPCFLAG_CPU_TERMINAL_UNWIND); });
	return ok;
}

static bool run(sheepshaver_cpu *cpu, powerpc_registers *live, uint8 *ram, uint8 *low)
{
	/* Heap: full banks and two memory images. 16-byte alignment for the vectors. */
	struct alignas(16) Store {
		powerpc_registers start[BANKS], solo[BANKS], end[BANKS], scratch[4];
	};
	void *raw = NULL;
	if (posix_memalign(&raw, 16, sizeof(Store)) != 0)
		return false;
	memset(raw, 0, sizeof(Store));
	Store &s = *(Store *)raw;
	std::string want(BANKS * PAGES * 0x1000u, '\0');

	Fixture f = {};
	f.cpu = cpu; f.live = live; f.ram = ram; f.low = low; f.ram_base = RAMBase;
	s_fx = &f;
	ns_virt_tick_rt *t = ns_virt_tick_state();
	bool ok = !t->armed && !t->counting;
	if (!ok)
		fprintf(stderr, "[BANK-SWAP] REJECT the work counter is already in use\n");
	for (int b = 0; ok && b < BANKS; ++b) {
		for (uint32 p = 0; p < PAGES; ++p)
			ok = ok && map_page(f, SDR1[0], VSID[b], EA_DATA + p * 0x1000u, PA_DATA[b] + p * 0x1000u) &&
			     map_page(f, SDR1[b], VSID_BOTH, EA_DATA + p * 0x1000u, PA_DATA[b] + p * 0x1000u);
		ok = ok && map_page(f, SDR1[0], VSID[b], EA_SHARED, PA_SHARED);
	}
	const uint32 pc[BANKS] = { write_loop0(f), write_loop1(f) };
	uint32 stwcx_pc = 0;
	const uint32 pc_shared = write_shared(f, &stwcx_pc);

	/* What each loop does alone, under the given maps. The pair runs that follow use the same. */
	auto alone = [&](Maps maps, const uint32 *iterations, const char *what) {
		f.maps = maps;
		f.iterations = iterations;
		seed_memory(f);
		bool finished = true;
		for (int b = 0; b < BANKS; ++b) {
			init_bank(f, s.start[b], b, pc[b], EA_DATA, iterations[b]);
			run_solo(f, b, pc[b], s.solo[b]);
			memcpy(&want[b * PAGES * 0x1000u], low + PA_DATA[b], PAGES * 0x1000u);
			finished = finished && s.solo[b].ctr == 0;
			fprintf(stderr, "[BANK-SWAP] solo maps=%s bank=%d finished=%d r8=%08x r9=%08x sum=%016llx vscr=%08x\n",
			        what, b, s.solo[b].ctr == 0, s.solo[b].gpr[8], s.solo[b].gpr[9],
			        (unsigned long long)s.solo[b].fpr[2].j, s.solo[b].vscr.get());
		}
		return finished && memory_equal(f, (const uint8 *)want.data()) && flat_untouched(f);
	};

	/* The primes matter: a loop of k blocks stops at the same block every turn when k divides
	 * N, so round numbers alone would never end a turn between lwarx and stwcx. */
	static const uint64 SWEEP[] = { 1000, 1009, 3163, 10007, 31627, 100003, 316223, 1000000 };
	uint64 splits = 0;
	auto pair = [&](uint64 units, bool flush, const char *what) {
		seed_memory(f);
		uint64 lanes[NS_VIRT_TICK_LANE_N];
		memcpy(lanes, t->lane, sizeof lanes);
		uint64 before[4], after[4];
		ns_xlate_jit_test_counts(before);
		const bool ran = run_swapped(f, s.start, s.end, units, UINT64_MAX, flush, false);
		ns_xlate_jit_test_counts(after);
		const char *d0 = ran ? bank_difference(s.end[0], s.solo[0]) : "did-not-run";
		const char *d1 = ran ? bank_difference(s.end[1], s.solo[1]) : "did-not-run";
		const bool mem = ran && memory_equal(f, (const uint8 *)want.data());
		const bool equal = !d0 && !d1 && mem && flat_untouched(f) &&
			f.stale_mmu == 0 && f.bad_recheck == 0;
		fprintf(stderr, "[BANK-SWAP] %s n=%llu equal=%d turns=%llu deferred=%llu stale_mmu=%llu bad_recheck=%llu bank0=%s bank1=%s memory=%d "
		        "jit_units=%llu interp_units=%llu jit_tlb_fills=%llu\n", what, (unsigned long long)units, equal,
		        (unsigned long long)f.turns, (unsigned long long)f.deferred,
		        (unsigned long long)f.stale_mmu, (unsigned long long)f.bad_recheck, d0 ? d0 : "same", d1 ? d1 : "same", mem,
		        (unsigned long long)(t->lane[NS_VIRT_TICK_LANE_JIT] - lanes[NS_VIRT_TICK_LANE_JIT]),
		        (unsigned long long)(t->lane[NS_VIRT_TICK_LANE_CACHED] - lanes[NS_VIRT_TICK_LANE_CACHED]),
		        (unsigned long long)(after[1] - before[1]));
		return equal;
	};
	auto shared = [&](uint64 units, uint64 cap, bool keep, const char *what) {
		seed_memory(f);
		for (int b = 0; b < BANKS; ++b) {
			init_bank(f, s.start[b], b, pc_shared, EA_SHARED, SHARED_ITERATIONS[b]);
			s.start[b].lr = stwcx_pc;
		}
		const bool ran = run_swapped(f, s.start, s.end, units, cap, true, keep);
		const uint32 got = ns_test_data_mmu_load_be32(low + PA_SHARED);
		const uint32 all = SHARED_ITERATIONS[0] + SHARED_ITERATIONS[1];
		fprintf(stderr, "[BANK-SWAP] %s n=%llu exact=%d counter=%u want=%u turns=%llu split=%llu finished=%d\n",
		        what, (unsigned long long)units, ran && got == all, got, all, (unsigned long long)f.turns,
		        (unsigned long long)f.split, ran);
		splits += f.split;
		return ran && got == all;
	};
	if (ok) {
		ok = alone(BY_BAT, MAPS_ITERATIONS, "bat");
		for (uint64 n : { 1009, 10007 })
			ok = pair(n, true, "pair-bat") && ok;
		ok = alone(BY_TABLE, MAPS_ITERATIONS, "table") && ok;
		for (uint64 n : { 1009, 10007 })
			ok = pair(n, true, "pair-table") && ok;
		ok = check_without_code(f, s.scratch) && ok;
		ok = alone(BY_SEGMENT, PAIR_ITERATIONS, "segment") && ok;
		for (uint64 n : SWEEP)
			ok = pair(n, true, "pair") && ok;
		for (uint64 n : SWEEP)
			ok = shared(n, UINT64_MAX, false, "shared") && ok;
		ok = ok && splits > 0;   /* else no turn ever ended inside a pair and `exact` says little */
		/* The controls run last and must fail. */
		for (int b = 0; b < BANKS; ++b)
			init_bank(f, s.start[b], b, pc[b], EA_DATA, PAIR_ITERATIONS[b]);
		ok = !pair(1000, false, "control-no-flush") && ok;
		ok = !shared(1009, UINT64_MAX, true, "control-keep-reservation") && ok;
		ok = !shared(1, SHORT_TURN_CAP, false, "control-short-turn") && ok;
	}
	drop_code(f);
	s_fx = NULL;
	free(raw);
	return ok;
}

} // namespace ns_bank_swap
