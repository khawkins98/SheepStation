/* #334 E0: two register banks take turns in one CPU object (NS_TEST_BANK_SWAP=1).
 * Asset-free: no guest, ROM or media. Run by jit-test/run-register-bank-swap.py.
 *
 * WHY: "two CPUs on one host thread" needs one thing to be true before anything else is worth
 * building: a program stopped at an arbitrary block boundary, with another program run in its
 * place, must finish exactly as if it had never been stopped. This checks that with the real
 * dispatcher, the real compiled code and real page tables.
 *
 * Two loops use the same virtual pages, but different segment registers send them to different
 * physical frames:
 *   loop 0  integer, carry and compare, with a double sum rounded to nearest
 *   loop 1  AltiVec (with saturation), a call, and a double sum rounded toward zero
 * Both keep state live across block boundaries (CA, CR, LR) that a wrong swap would damage.
 * Every register that a loop does not use holds a value that names its bank.
 *
 *   pair     loop 0 and loop 1, swapped every N work units. Every register and both sets of
 *            frames must equal the solo runs, and after each swap the memory-management code
 *            must hold the new bank's segment registers, BATs, SDR1 and MSR. The solo runs use
 *            neither the swap nor the work counter, so they are independent of what is under test.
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

namespace ns_bank_swap {

enum { PAGES = 8, BANKS = 2 };
static const uint32 EA_DATA   = 0x10100000u;   /* both loops */
static const uint32 EA_SHARED = 0x10200000u;   /* the counter */
static const uint32 PA_SHARED = 0x00500000u;
static const uint32 PA_DATA[BANKS] = { 0x00300000u, 0x00400000u };
static const uint32 VSID[BANKS]    = { 0x00123456u, 0x000abcdeu };
/* VEC, FP, DR; IR=0, EE=0, PR=0. RI differs: it has no effect here, but shows that MSR moves. */
static const uint32 MSR_RUN[BANKS] = { 0x02002010u, 0x02002012u };
/* Enough blocks that a turn of 1,000,000 units still ends inside both loops. */
static const uint32 PAIR_ITERATIONS[BANKS]   = { 900000u, 700000u };
static const uint32 SHARED_ITERATIONS[BANKS] = { 700000u, 600000u };
/* short-turn never finishes by design, so it stops here. */
static const uint64 SHORT_TURN_CAP = 20000u;

struct Fixture {
	sheepshaver_cpu *cpu;
	powerpc_registers *live;     /* the registers the engine runs on */
	uint8 *ram, *low;
	uint32 ram_base;

	/* one run */
	powerpc_registers *parked;   /* the bank that is not running */
	int running;
	bool other_finished, flush, keep_reservation, aborted;
	uint32 kept_valid[BANKS], kept_addr[BANKS];
	uint64 turn_units, turn_cap, turns, split, deferred, stale_mmu;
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

/* Page tables: the same virtual pages under two VSIDs. R and C are already set, so the walk
 * never writes a PTE. */
static bool map_page(Fixture &f, uint32 vsid, uint32 ea, uint32 pa)
{
	const uint32 page = (ea >> 12) & 0xffffu;
	const uint32 pteg = ns_test_data_mmu_pteg(vsid, page, NS_TEST_DATA_MMU_SDR1);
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
	r.fpscr = b ? 1u : 0u;                     /* RN: toward zero, nearest */
	r.lr = tag | 0x40cu;
	r.ctr = iterations;
	r.pc = pc;
	r.vrsave = tag | 0x500u;
	r.sprg[0] = NS_TEST_DATA_MMU_KDP;
	r.sprg[1] = tag | 0x601u;
	r.sprg[2] = tag | 0x602u;
	r.sprg[3] = NS_TEST_DATA_MMU_TABLE;
	r.srr0 = tag | 0x700u;
	r.srr1 = tag | 0x710u;
	r.dsisr = tag | 0x720u;
	r.dar = tag | 0x730u;
	r.hid0 = tag | 0x740u;
	r.sdr1 = NS_TEST_DATA_MMU_SDR1;
	for (uint32 i = 0; i < 16; ++i)
		r.sr[i] = 0x40000000u | ((b ? 0x00500000u : 0x00600000u) + i);
	r.sr[EA_DATA >> 28] = 0x40000000u | VSID[b];
	r.msr = MSR_RUN[b];
	r.thrm1 = tag & 0x7f800000u;               /* a threshold; no valid bit, so no sampling */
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
	if (!cpu->swap_register_bank(f.parked, f.flush)) {
		++f.deferred;
		t->deadline = t->work + 1;   /* not a safe point: the next block */
		return;
	}
	f.stale_mmu += !mmu_copy_matches(*f.live);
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
	init_bank(f, *f.live, b, pc, EA_DATA, PAIR_ITERATIONS[b]);
	for (uint32 i = 0; i < 16; ++i)
		pml_live_notify_sr(i, f.live->sr[i]);
	pml_live_notify_sdr1(f.live->sdr1);
	f.cpu->set_msr_for_test(MSR_RUN[b]);
	ns_xlate_flush("mtsr");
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
	f.turns = f.split = f.deferred = f.stale_mmu = 0;

	/* Bank 0 goes live; its slot now holds what was live before and is refilled below. */
	if (!f.cpu->swap_register_bank(&end[0]))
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
		ok = f.cpu->swap_register_bank(f.parked);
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

static bool run(sheepshaver_cpu *cpu, powerpc_registers *live, uint8 *ram, uint8 *low)
{
	/* Heap: three full banks and two memory images. 16-byte alignment for the vectors. */
	struct alignas(16) Store {
		powerpc_registers start[BANKS], solo[BANKS], end[BANKS];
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
			ok = ok && map_page(f, VSID[b], EA_DATA + p * 0x1000u, PA_DATA[b] + p * 0x1000u);
		ok = ok && map_page(f, VSID[b], EA_SHARED, PA_SHARED);
	}
	const uint32 pc[BANKS] = { write_loop0(f), write_loop1(f) };
	uint32 stwcx_pc = 0;
	const uint32 pc_shared = write_shared(f, &stwcx_pc);

	/* What each loop does alone. */
	if (ok) {
		seed_memory(f);
		for (int b = 0; b < BANKS; ++b) {
			init_bank(f, s.start[b], b, pc[b], EA_DATA, PAIR_ITERATIONS[b]);
			run_solo(f, b, pc[b], s.solo[b]);
			memcpy(&want[b * PAGES * 0x1000u], low + PA_DATA[b], PAGES * 0x1000u);
			const bool finished = s.solo[b].ctr == 0;
			fprintf(stderr, "[BANK-SWAP] solo bank=%d finished=%d r8=%08x r9=%08x sum=%016llx vscr=%08x\n",
			        b, finished, s.solo[b].gpr[8], s.solo[b].gpr[9],
			        (unsigned long long)s.solo[b].fpr[2].j, s.solo[b].vscr.get());
			ok = ok && finished;
		}
		ok = ok && memory_equal(f, (const uint8 *)want.data()) && flat_untouched(f);
	}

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
		const bool equal = !d0 && !d1 && mem && flat_untouched(f) && f.stale_mmu == 0;
		fprintf(stderr, "[BANK-SWAP] %s n=%llu equal=%d turns=%llu deferred=%llu stale_mmu=%llu bank0=%s bank1=%s memory=%d "
		        "jit_units=%llu interp_units=%llu jit_tlb_fills=%llu\n", what, (unsigned long long)units, equal,
		        (unsigned long long)f.turns, (unsigned long long)f.deferred,
		        (unsigned long long)f.stale_mmu, d0 ? d0 : "same", d1 ? d1 : "same", mem,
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
