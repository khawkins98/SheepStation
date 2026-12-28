/* Standalone unit test for mmio_bus.cpp. Build: make -C SheepShaver/src/machine test */
#include "mmio_bus.h"
#include "ns_diagnostics_gate.h"
#include <assert.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

static uint64_t last_read_addr; static unsigned last_read_size; static unsigned read_calls;
static uint64_t fake_read(void *, uint32_t addr, unsigned size)
{ read_calls++; last_read_addr = addr; last_read_size = size; return 0xA5; }
static uint32_t last_write_addr; static uint64_t last_write_val;
static void fake_write(void *, uint32_t addr, unsigned size, uint64_t v)
{ last_write_addr = addr; (void)size; last_write_val = v; }
static int idle_calls = 0;
static bool fake_idle(void *, uint32_t, uint64_t) { idle_calls++; return false; }
static bool always_idle(void *, uint32_t, uint64_t) { return true; }

int main()
{
	// Inactive by default; range check false everywhere.
	CHECK(!mmio_bus_active);
	CHECK(!MMIOBusInRange(0xF3012002));

	static const MMIODevice scc = { "scc-test", 0, fake_read, fake_write, fake_idle };
	static const MMIODevice stub = { "macio-stub", 0, fake_read, fake_write, 0 };
	static const MMIODevice lazy = { "idle-test", 0, fake_read, fake_write, always_idle };
	// Container first, then contained region (most-specific wins), plus reserved sparse slot.
	CHECK(MMIOBusRegister(0xF3000000, 0x80000, MMIO_TRAPPED, &stub));
	CHECK(MMIOBusRegister(0xF3012000, 0x1000, MMIO_TRAPPED, &scc));
	const int lazy_slot = MMIOBusReserveSparse(0xF3020000, 0x1000, &lazy);
	CHECK(lazy_slot >= 0);
	// Partial overlap rejected (against normal and reserved regions).
	CHECK(!MMIOBusRegister(0xF307F000, 0x2000, MMIO_TRAPPED, &stub));
	CHECK(!MMIOBusRegister(0xF3020800, 0x1000, MMIO_TRAPPED, &stub));
	MMIOBusActivate();
	CHECK(mmio_bus_active);
	CHECK(MMIOBusInRange(0xF3000000) && MMIOBusInRange(0xF307FFFF));
	CHECK(!MMIOBusInRange(0xF2FFFFFF) && !MMIOBusInRange(0xF3080000));
	// Disarmed reserved slot inside stub is invisible to Lookup until armed.
	CHECK(MMIOBusLookup(0xF3020000) == MMIOBusLookup(0xF3016000));

	// Most-specific dispatch.
	int r_scc = MMIOBusLookup(0xF3012002);
	int r_stub = MMIOBusLookup(0xF3016000);
	CHECK(r_scc >= 0 && r_stub >= 0 && r_scc != r_stub);
	char name[32]; uint32_t base, size; MMIORegionStats st;
	CHECK(MMIOBusGetStats(r_scc, name, &base, &size, &st));
	CHECK(strcmp(name, "scc-test") == 0 && base == 0xF3012000 && size == 0x1000);
	uint64_t resolved_generation = MMIOBusRegistryGeneration();
	CHECK(MMIOBusRegistryGenerationFast() == resolved_generation);
	MMIOResolvedSpan strict_scc;
	MMIOResolvedSpan classified;
	CHECK(MMIOBusClassifySpan(0xF3030010u, 4, &classified) == MMIO_SPAN_RESOLVED);
	CHECK(MMIOBusClassifySpan(0xF2000000u, 4, &classified) == MMIO_SPAN_ABSENT);
	CHECK(MMIOBusClassifySpan(0xF3011FFFu, 2, &classified) == MMIO_SPAN_INVALID);
	CHECK(MMIOBusClassifySpan(0xFFFFFFFFu, 2, &classified) == MMIO_SPAN_INVALID);
	CHECK(MMIOBusResolveSpan(0xF3012002, 2, &strict_scc));
	CHECK(strict_scc.region_index() == r_scc &&
	      strict_scc.generation() == resolved_generation &&
	      strict_scc.addr() == 0xF3012002 && strict_scc.size() == 2);
	/* Rejection is side-effect-free: a default token and a null read result must
	 * not dispatch, alter output, or increment the owning region's counters. */
	MMIOResolvedSpan default_span;
	uint64_t rejected_value = 0x1122334455667788ull;
	last_read_addr = 0;
	last_write_addr = 0;
	CHECK(!MMIOBusReadResolvedStrict(&default_span, &rejected_value));
	CHECK(rejected_value == 0x1122334455667788ull && last_read_addr == 0);
	CHECK(!MMIOBusWriteResolvedStrict(&default_span, 0x77) && last_write_addr == 0);
	CHECK(!MMIOBusReadResolvedStrict(&strict_scc, NULL) && last_read_addr == 0);
	CHECK(MMIOBusGetStats(r_scc, name, &base, &size, &st) &&
	      st.reads == 0 && st.writes == 0);

	CHECK(MMIOBusRead(0xF3012002, 1) == 0xA5);
	CHECK(MMIOBusReadResolved(r_scc, resolved_generation, 0xF3012002, 1) == 0xA5);
	CHECK(MMIOBusReadResolved(-1, resolved_generation, 0xF3012002, 1) == 0xA5);
	uint64_t strict_value = 0;
	CHECK(MMIOBusReadResolvedStrict(&strict_scc, &strict_value) && strict_value == 0xA5);
	CHECK(last_read_addr == 0xF3012002 && last_read_size == 2);
	// Size propagation for wide accesses.
	(void)MMIOBusRead(0xF3012002, 8);
	CHECK(last_read_size == 8);
	MMIOBusWrite(0xF3012006, 1, 0x42);
	MMIOBusWriteResolved(r_scc, resolved_generation, 0xF3012006, 1, 0x43);
	MMIOResolvedSpan strict_write;
	CHECK(MMIOBusResolveSpan(0xF3012006, 1, &strict_write));
	CHECK(MMIOBusWriteResolvedStrict(&strict_write, 0x44));
	CHECK(last_write_addr == 0xF3012006 && last_write_val == 0x44);
	CHECK(idle_calls == 5);   // strict, resolved, fallback, and ordinary reads share the idle path

	CHECK(MMIOBusGetStats(r_scc, name, &base, &size, &st));
	CHECK(st.reads == 5 && st.writes == 3 && st.jit_faults == 0);
	MMIOBusCountJITFault(0xF3012002);
	CHECK(MMIOBusGetStats(r_scc, name, &base, &size, &st) && st.jit_faults == 1);

	// --- Idle-streak / sleep path: arm reserved sparse slot inside stub ---
	// Post-activation registration must fail closed.
	CHECK(!MMIOBusRegister(0xF3090000, 0x100, MMIO_TRAPPED, &lazy));
	CHECK(!MMIOBusRegister(0x81000000, 0x1000, MMIO_APERTURE, &lazy));
	CHECK(MMIOBusReserveSparse(0xFF004000, 0x4000, &lazy) < 0);
	CHECK(!MMIOBusSetReservedActive(-1, true, nullptr));
	CHECK(!MMIOBusSetReservedActive(r_scc, true, nullptr));
	CHECK(MMIOBusSetReservedActive(lazy_slot, true, nullptr));
	int r_lazy = MMIOBusLookup(0xF3020000);
	CHECK(r_lazy == lazy_slot);
	// A later contained region changes ownership at the same address. The stale
	// broad token must fall back and reach the new, more-specific region.
	CHECK(MMIOBusRegistryGeneration() != resolved_generation);
	CHECK(MMIOBusRegistryGenerationFast() == MMIOBusRegistryGeneration());
	CHECK(MMIOBusReadResolved(r_stub, resolved_generation, 0xF3020000, 1) == 0xA5);
	/* Strict tokens never follow the compatibility path's ownership fallback. */
	last_read_addr = 0;
	CHECK(!MMIOBusReadResolvedStrict(&strict_scc, &strict_value));
	CHECK(last_read_addr == 0);
	last_write_addr = 0;
	CHECK(!MMIOBusWriteResolvedStrict(&strict_write, 0x99));
	CHECK(last_write_addr == 0);
	MMIORegionStats broad_stats;
	CHECK(MMIOBusGetStats(r_stub, name, &base, &size, &broad_stats) && broad_stats.reads == 0);
	CHECK(MMIOBusGetStats(r_scc, name, &base, &size, &st) && st.writes == 3);
	CHECK(MMIOBusGetStats(r_lazy, name, &base, &size, &st) && st.reads == 1);
	MMIOBusWrite(0xF3020000, 1, 0);   // reset the idle streak before its focused checks
	for (int i = 0; i < MMIO_IDLE_THRESHOLD; i++)
		(void)MMIOBusRead(0xF3020000, 1);
	CHECK(MMIOBusGetStats(r_lazy, name, &base, &size, &st) && st.idle_sleeps == 1);
	// A write resets the streak: THRESHOLD-1 more idle reads stay at 1 sleep...
	MMIOBusWrite(0xF3020000, 1, 0);
	for (int i = 0; i < MMIO_IDLE_THRESHOLD - 1; i++)
		(void)MMIOBusRead(0xF3020000, 1);
	CHECK(MMIOBusGetStats(r_lazy, name, &base, &size, &st) && st.idle_sleeps == 1);
	// ...and one more read crosses the threshold again.
	(void)MMIOBusRead(0xF3020000, 1);
	CHECK(MMIOBusGetStats(r_lazy, name, &base, &size, &st) && st.idle_sleeps == 2);

	// --- Phase 2 (after reset): containment, unregister, pin, alias, concurrency ---
	MMIOBusReset();
	static const MMIODevice inner = { "inner", 0, fake_read, fake_write, 0 };
	static const MMIODevice outer = { "outer", 0, fake_read, fake_write, 0 };
	CHECK(MMIOBusRegister(0xF3000000, 0x80000, MMIO_TRAPPED, &stub));
	CHECK(MMIOBusRegister(0xF3012000, 0x1000, MMIO_TRAPPED, &scc));
	CHECK(MMIOBusRegister(0xF3040000, 0x100, MMIO_TRAPPED, &inner));
	CHECK(MMIOBusRegister(0xF3040000, 0x1000, MMIO_TRAPPED, &outer));
	static MMIOAliasDevice alias_state = { 0xE0000400u, 0xF3012000u, 0x100u };
	static const MMIODevice alias_dev = {
		"alias-test", &alias_state, MMIOAliasRead, MMIOAliasWrite, 0
	};
	CHECK(MMIOBusRegister(alias_state.alias_base, alias_state.size,
	                      MMIO_TRAPPED_SPARSE, &alias_dev));
	struct ConcState {
		int in_cs;
		uint64_t a;
		uint64_t b;
		uint64_t overlaps;
		uint64_t mismatches;
		int region_idx;
		uint64_t gen;
		uint32_t addr;
		unsigned iters;
		volatile int start;
	};
	struct ConcOps {
		static void touch(ConcState *s)
		{
			if (__atomic_add_fetch(&s->in_cs, 1, __ATOMIC_ACQ_REL) != 1)
				__atomic_add_fetch(&s->overlaps, 1, __ATOMIC_RELAXED);
			if (s->a != s->b)
				__atomic_add_fetch(&s->mismatches, 1, __ATOMIC_RELAXED);
			s->a++;
			// Brief work inside the lock to widen the overlap window if broken.
			asm volatile("" ::: "memory");
			s->b++;
			if (__atomic_sub_fetch(&s->in_cs, 1, __ATOMIC_ACQ_REL) != 0)
				__atomic_add_fetch(&s->overlaps, 1, __ATOMIC_RELAXED);
		}
		static uint64_t read(void *op, uint32_t, unsigned)
		{
			ConcState *s = (ConcState *)op;
			touch(s);
			return s->a;
		}
		static void write(void *op, uint32_t, unsigned, uint64_t)
		{
			ConcState *s = (ConcState *)op;
			touch(s);
		}
		static void with_cb(void *op)
		{
			touch((ConcState *)op);
		}
		static void *worker_with_region(void *arg)
		{
			ConcState *s = (ConcState *)arg;
			while (!__atomic_load_n(&s->start, __ATOMIC_ACQUIRE)) {}
			for (unsigned i = 0; i < s->iters; ++i)
				assert(MMIOBusWithRegion(s->addr, with_cb, s));
			return NULL;
		}
	};
	static ConcState conc = {};
	static const MMIODevice conc_dev = {
		"conc-test", &conc, ConcOps::read, ConcOps::write, nullptr
	};
	CHECK(MMIOBusRegister(0xF3050000u, 0x100u, MMIO_TRAPPED, &conc_dev));
	CHECK(MMIOBusRegister(0xF3060000, 0x100, MMIO_TRAPPED, &lazy));
	MMIOBusActivate();
	r_scc = MMIOBusLookup(0xF3012002);
	int r_inner = MMIOBusLookup(0xF3040000);
	CHECK(r_inner >= 0);
	CHECK(MMIOBusGetStats(r_inner, name, &base, &size, &st) && strcmp(name, "inner") == 0);
	CHECK(MMIOBusClassifySpan(0xF303FFFFu, 2, &classified) == MMIO_SPAN_INVALID);

	// M2: run a callback under the owning region's lock (scheduler callbacks).
	static uint32_t with_region_called;
	struct WR { static void fn(void *op) { with_region_called = *(uint32_t *)op + 1; } };
	uint32_t token = 41;
	CHECK(MMIOBusWithRegion(0xF3012002, WR::fn, &token));
	CHECK(with_region_called == 42);
	CHECK(!MMIOBusWithRegion(0xF2000000, WR::fn, &token));   // no owning region
	MMIOPinnedRegionLock pin, absent;
	CHECK(MMIOBusPinRegionLock(0xF3012000, 0x1000, &pin));
	CHECK(!MMIOBusPinRegionLock(0xF3012002, 1, &absent)); // containing region is insufficient
	CHECK(MMIOBusTryPinnedRegion(pin, WR::fn, &token));
	CHECK(!MMIOBusTryPinnedRegion(absent, WR::fn, &token));
	// The pinned owner outlives unrelated appended/removed NVRAM-like regions.
	CHECK(MMIOBusUnregisterLast(&lazy));
	CHECK(MMIOBusTryPinnedRegion(pin, WR::fn, &token));
	struct NonblockingObserver {
		static void no_call(void *) { assert(false); }
		static void held(void *opaque) {
			MMIOPinnedRegionLock *pin = static_cast<MMIOPinnedRegionLock *>(opaque);
			assert(!MMIOBusTryPinnedRegion(*pin, no_call, NULL));
		}
	};
	CHECK(MMIOBusWithRegion(0xF3012002, NonblockingObserver::held, &pin)); // busy observer refuses immediately instead of blocking SDL


	/* Firmware-translated aliases must reach the original device with the
	 * translated address and retain the target region's locking path. This is
	 * the PCI-I/O-to-register-window shape used by Rage128 BAR1. */
	MMIOResolvedSpan alias_edge;
	CHECK(!MMIOBusResolveSpan(alias_state.alias_base + 0xff, 2, &alias_edge));
	MMIORegionStats target_before;
	CHECK(MMIOBusGetStats(r_scc, name, &base, &size, &target_before));
	last_read_addr = 0; last_read_size = 0;
	CHECK(MMIOBusRead(alias_state.alias_base + 0x22, 2) == 0xA5);
	CHECK(last_read_addr == alias_state.target_base + 0x22 && last_read_size == 2);
	MMIOBusWrite(alias_state.alias_base + 0x44, 1, 0x5a);
	CHECK(last_write_addr == alias_state.target_base + 0x44 &&
	      last_write_val == 0x5a);
	int r_alias = MMIOBusLookup(alias_state.alias_base);
	CHECK(r_alias >= 0 && MMIOBusGetStats(r_alias, name, &base, &size, &st));
	CHECK(strcmp(name, "alias-test") == 0 && st.reads == 1 && st.writes == 1);
	CHECK(MMIOBusGetStats(r_scc, name, &base, &size, &st) &&
	      st.reads == target_before.reads + 1 &&
	      st.writes == target_before.writes + 1);
	/* A cycle may start inside the alias yet cross its resource boundary. Reject
	 * it before target dispatch, exactly as the 0x100-byte ATI BAR requires. */
	last_read_addr = 0;
	CHECK(MMIOAliasRead(&alias_state, alias_state.alias_base + 0xff, 2) == ~0ULL);
	CHECK(last_read_addr == 0);
	last_write_addr = 0;
	MMIOAliasWrite(&alias_state, alias_state.alias_base + 0xfe, 4, 0x1234);
	CHECK(last_write_addr == 0);

	/* Exact post-publication interpreter receipt: one strict scalar dispatch,
	 * never a broad-hull retry or per-byte callback. */
	MMIOResolvedSpan exact_newworld;
	CHECK(MMIOBusClassifySpan(0xF3030010u, 4, &exact_newworld) == MMIO_SPAN_RESOLVED);
	const unsigned calls_before_exact = read_calls;
	uint64_t exact_value = 0;
	CHECK(MMIOBusReadResolvedStrict(&exact_newworld, &exact_value));
	CHECK(read_calls == calls_before_exact + 1 && last_read_addr == 0xF3030010u &&
	      last_read_size == 4 && exact_value == 0xA5);

	// #3493: 2-thread mutual-exclusion stress test exercising resolved read/write
	// concurrently with MMIOBusWithRegion on the same region under os_unfair_lock.
	conc.region_idx = MMIOBusLookup(0xF3050000u);
	conc.gen = MMIOBusRegistryGenerationFast();
	conc.addr = 0xF3050004u;
	conc.iters = 20000u;
	CHECK(conc.region_idx >= 0 && conc.gen == MMIOBusRegistryGeneration());
	pthread_t conc_thread;
	CHECK(pthread_create(&conc_thread, NULL, ConcOps::worker_with_region, &conc) == 0);
	__atomic_store_n(&conc.start, 1, __ATOMIC_RELEASE);
	for (unsigned i = 0; i < conc.iters; ++i) {
		MMIOBusWriteResolved(conc.region_idx, conc.gen, conc.addr, 4, i);
		(void)MMIOBusReadResolved(conc.region_idx, conc.gen, conc.addr, 4);
	}
	CHECK(pthread_join(conc_thread, NULL) == 0);
	CHECK(conc.overlaps == 0 && conc.mismatches == 0);
	CHECK(conc.a == (uint64_t)conc.iters * 3u && conc.b == conc.a);
	CHECK(MMIOBusGetStats(conc.region_idx, name, &base, &size, &st) &&
	      st.reads == conc.iters && st.writes == conc.iters);

    // Capacity remains bounded, and a refusal identifies the resource exhausted.
    MMIOBusReset();
    static const MMIODevice filler={"capacity-fixture",nullptr,fake_read,fake_write,nullptr};
    for(unsigned i=0;i<MMIO_MAX_REGIONS;++i)
        CHECK(MMIOBusRegister(0x100000+i*0x1000,0x100,MMIO_TRAPPED,&filler));
    FILE *capture=tmpfile();CHECK(capture);fflush(stderr);
    int saved=dup(STDERR_FILENO);CHECK(saved>=0);CHECK(dup2(fileno(capture),STDERR_FILENO)>=0);
    CHECK(!MMIOBusRegister(0x200000,0x100,MMIO_TRAPPED,&filler));
    fflush(stderr);CHECK(dup2(saved,STDERR_FILENO)>=0);close(saved);rewind(capture);
    char refusal[256]={};CHECK(fgets(refusal,sizeof refusal,capture));fclose(capture);
    CHECK(strstr(refusal,"registration refused: region capacity=")&&strstr(refusal,"device=capacity-fixture"));
    CHECK(MMIOBusLookup(0x200000)<0);

	// --- Reserved sparse slot lifecycle, invariants, and concurrent stress ---
	MMIOBusReset();
	struct ReservedCtx {
		uint64_t magic;
		uint32_t reads;
		uint32_t writes;
		uint32_t last_addr;
		uint64_t last_val;
		volatile int enter_slow_read;
		volatile int in_read;
		volatile int read_done;
	};
	struct ReservedOps {
		static uint64_t read(void *op, uint32_t addr, unsigned size)
		{
			assert(op != NULL);
			ReservedCtx *c = (ReservedCtx *)op;
			assert(c->magic == 0xCAFE12345678ULL);
			if (__atomic_load_n(&c->enter_slow_read, __ATOMIC_ACQUIRE)) {
				__atomic_store_n(&c->in_read, 1, __ATOMIC_RELEASE);
				usleep(3000);
				__atomic_store_n(&c->read_done, 1, __ATOMIC_RELEASE);
			}
			__atomic_add_fetch(&c->reads, 1, __ATOMIC_RELAXED);
			(void)addr; (void)size;
			return 0x5A5A0000ULL | (addr & 0xFFFFu);
		}
		static void write(void *op, uint32_t addr, unsigned size, uint64_t val)
		{
			assert(op != NULL);
			ReservedCtx *c = (ReservedCtx *)op;
			assert(c->magic == 0xCAFE12345678ULL);
			__atomic_add_fetch(&c->writes, 1, __ATOMIC_RELAXED);
			c->last_addr = addr;
			c->last_val = val;
			(void)size;
		}
		static void with_noop(void *op)
		{
			assert(op != NULL);
			__atomic_add_fetch((uint32_t *)op, 1, __ATOMIC_RELAXED);
		}
	};
	static const MMIODevice reserved_dev = {
		"reserved-nvram-test", nullptr, ReservedOps::read, ReservedOps::write, nullptr
	};
	static uint8_t ap_backing[0x4000];
	CHECK(MMIOBusRegister(0xF3000000u, 0x100u, MMIO_TRAPPED, &stub));
	const int rslot = MMIOBusReserveSparse(0xFF004000u, 0x4000u, &reserved_dev);
	CHECK(rslot >= 0);
	// Partial overlap against a disarmed reserved slot must still be refused.
	CHECK(!MMIOBusRegister(0xFF003000u, 0x2000u, MMIO_TRAPPED, &stub));
	CHECK(!MMIOBusRegister(0xFF007000u, 0x2000u, MMIO_TRAPPED, &stub));
	CHECK(MMIOBusReserveSparse(0xFF003000u, 0x2000u, &reserved_dev) < 0);
	// Aperture host backing at the same range is allowed while reserved slot is disarmed.
	CHECK(MMIOBusRegister(0xFF004000u, 0x4000u, MMIO_APERTURE, &stub));
	CHECK(MMIOApertureSetHostBacking(0xFF004000u, 0x4000u, ap_backing));

	auto count_regions = []() -> int {
		char n[32]; uint32_t b, sz; MMIORegionStats s;
		int c = 0;
		while (MMIOBusGetStats(c, n, &b, &sz, &s)) ++c;
		return c;
	};
	const int inv_regions = count_regions();
	const int inv_sparse = mmio_sparse_count;
	const uint32_t inv_bus_lo = mmio_bus_lo;
	const uint32_t inv_bus_hi = mmio_bus_hi;
	MMIOBusActivate();
	// Post-activation register/reserve fail closed.
	CHECK(!MMIOBusRegister(0xF3080000u, 0x100u, MMIO_TRAPPED, &stub));
	CHECK(MMIOBusReserveSparse(0x88000000u, 0x1000u, &reserved_dev) < 0);

	// Disarmed: completely invisible.
	CHECK(!MMIOBusInRange(0xFF004000u) && !MMIOBusInRange(0xFF007FFFu));
	CHECK(MMIOBusLookup(0xFF004000u) < 0);
	CHECK(!MMIOBusSpanIntersects(0xFF004000u, 0x4000u));
	CHECK(MMIOBusSpanIntersects(0xF3000000u, 0x100u));
	CHECK(MMIOBusClassifySpan(0xFF004000u, 4, &classified) == MMIO_SPAN_ABSENT);
	uint32_t with_cnt = 0;
	CHECK(!MMIOBusWithRegion(0xFF004000u, ReservedOps::with_noop, &with_cnt));
	CHECK(with_cnt == 0);

	// Armed: visible and receives active_opaque (not dev->opaque == nullptr).
	ReservedCtx rctx = { 0xCAFE12345678ULL, 0, 0, 0, 0, 0, 0, 0 };
	CHECK(MMIOBusSetReservedActive(rslot, true, &rctx));
	CHECK(count_regions() == inv_regions && mmio_sparse_count == inv_sparse &&
	      mmio_bus_lo == inv_bus_lo && mmio_bus_hi == inv_bus_hi);
	CHECK(MMIOBusInRange(0xFF004000u) && MMIOBusInRange(0xFF007FFFu));
	CHECK(!MMIOBusInRange(0xFF003FFFu) && !MMIOBusInRange(0xFF008000u));
	CHECK(MMIOBusLookup(0xFF004000u) == rslot);
	CHECK(MMIOBusSpanIntersects(0xFF004000u, 0x4000u));
	CHECK(MMIOBusClassifySpan(0xFF004000u, 4, &classified) == MMIO_SPAN_RESOLVED);
	CHECK(MMIOBusRead(0xFF004010u, 4) == 0x5A5A4010ULL);
	MMIOBusWrite(0xFF004020u, 1, 0x77);
	CHECK(rctx.reads == 1 && rctx.writes == 1 && rctx.last_addr == 0xFF004020u && rctx.last_val == 0x77);
	uint64_t strict_rval = 0;
	CHECK(MMIOBusReadResolvedStrict(&classified, &strict_rval) && strict_rval == 0x5A5A4000ULL);
	CHECK(MMIOBusWriteResolvedStrict(&classified, 0x88));
	CHECK(MMIOBusWithRegion(0xFF004000u, ReservedOps::with_noop, &with_cnt) && with_cnt == 1);

	// Disarmed again: invisible, strict fail closed without invoking null-opaque callbacks.
	CHECK(MMIOBusSetReservedActive(rslot, false, nullptr));
	CHECK(count_regions() == inv_regions && mmio_sparse_count == inv_sparse &&
	      mmio_bus_lo == inv_bus_lo && mmio_bus_hi == inv_bus_hi);
	CHECK(!MMIOBusInRange(0xFF004000u) && !MMIOBusInRange(0xFF007FFFu));
	CHECK(MMIOBusLookup(0xFF004000u) < 0);
	CHECK(!MMIOBusSpanIntersects(0xFF004000u, 0x4000u));
	CHECK(MMIOBusSpanIntersects(0xF3000000u, 0x100u));
	CHECK(MMIOBusClassifySpan(0xFF004000u, 4, &classified) == MMIO_SPAN_ABSENT);
	CHECK(!MMIOBusReadResolvedStrict(&classified, &strict_rval));
	CHECK(!MMIOBusWriteResolvedStrict(&classified, 0x99));
	CHECK(!MMIOBusWithRegion(0xFF004000u, ReservedOps::with_noop, &with_cnt));
	CHECK(rctx.reads == 2 && rctx.writes == 2 && with_cnt == 1);

	// Deterministic in-flight lock drain: disarm waits for active read to finish.
	rctx.enter_slow_read = 1;
	rctx.in_read = 0;
	rctx.read_done = 0;
	CHECK(MMIOBusSetReservedActive(rslot, true, &rctx));
	struct SlowReadArg { uint64_t val; } slow_arg = { 0 };
	pthread_t slow_reader;
	CHECK(pthread_create(&slow_reader, NULL, [](void *a) -> void * {
		static_cast<SlowReadArg *>(a)->val = MMIOBusRead(0xFF004004u, 4);
		return NULL;
	}, &slow_arg) == 0);
	while (!__atomic_load_n(&rctx.in_read, __ATOMIC_ACQUIRE)) {}
	CHECK(MMIOBusSetReservedActive(rslot, false, nullptr));
	CHECK(__atomic_load_n(&rctx.read_done, __ATOMIC_ACQUIRE) == 1);
	CHECK(pthread_join(slow_reader, NULL) == 0);
	CHECK(slow_arg.val == 0x5A5A4004ULL);
	rctx.enter_slow_read = 0;

	// Multi-threaded stress test: reader threads vs lifecycle arm/disarm thread.
	struct StressShared {
		int slot;
		ReservedCtx *ctx;
		volatile int readers_ready;
		volatile int stop;
		uint64_t dense_failures;
		uint64_t strict_reads;
		uint64_t in_range_true;
	};
	StressShared stress = { rslot, &rctx, 0, 0, 0, 0, 0 };
	auto stress_reader = [](void *arg) -> void * {
		StressShared *s = (StressShared *)arg;
		__atomic_add_fetch(&s->readers_ready, 1, __ATOMIC_RELEASE);
		while (!__atomic_load_n(&s->stop, __ATOMIC_ACQUIRE)) {
			(void)MMIOBusInRange(0xFF004000u);
			if (MMIOBusInRange(0xFF004000u))
				__atomic_add_fetch(&s->in_range_true, 1, __ATOMIC_RELAXED);
			(void)MMIOBusSpanIntersects(0xFF004000u, 0x4000u);
			if (!MMIOBusSpanIntersects(0xF3000000u, 0x100u))
				__atomic_add_fetch(&s->dense_failures, 1, __ATOMIC_RELAXED);
			MMIOResolvedSpan sp;
			if (MMIOBusResolveSpan(0xFF004000u, 4, &sp)) {
				uint64_t val = 0;
				if (MMIOBusReadResolvedStrict(&sp, &val)) {
					assert(val == 0x5A5A4000ULL);
					__atomic_add_fetch(&s->strict_reads, 1, __ATOMIC_RELAXED);
				}
			}
			uint32_t cnt = 0;
			(void)MMIOBusWithRegion(0xFF004000u, ReservedOps::with_noop, &cnt);
		}
		return NULL;
	};
	pthread_t readers[2];
	for (int t = 0; t < 2; ++t)
		CHECK(pthread_create(&readers[t], NULL, stress_reader, &stress) == 0);
	while (__atomic_load_n(&stress.readers_ready, __ATOMIC_ACQUIRE) < 2)
		usleep(100);
	CHECK(MMIOBusSetReservedActive(rslot, true, &rctx));
	while (__atomic_load_n(&stress.in_range_true, __ATOMIC_ACQUIRE) == 0 ||
	       __atomic_load_n(&stress.strict_reads, __ATOMIC_ACQUIRE) == 0)
		usleep(100);
	CHECK(MMIOBusSetReservedActive(rslot, false, nullptr));
	for (int iter = 0; iter < 500; ++iter) {
		CHECK(MMIOBusSetReservedActive(rslot, true, &rctx));
		CHECK(count_regions() == inv_regions && mmio_sparse_count == inv_sparse &&
		      mmio_bus_lo == inv_bus_lo && mmio_bus_hi == inv_bus_hi);
		CHECK(MMIOBusSetReservedActive(rslot, false, nullptr));
	}
	__atomic_store_n(&stress.stop, 1, __ATOMIC_RELEASE);
	for (int t = 0; t < 2; ++t)
		CHECK(pthread_join(readers[t], NULL) == 0);
	CHECK(stress.dense_failures == 0);
	CHECK(stress.in_range_true > 0 && stress.strict_reads > 0);
	CHECK(!MMIOBusInRange(0xFF004000u));
	CHECK(MMIOBusSpanIntersects(0xF3000000u, 0x100u));

	// --- Lock-rank assertions: DBDMA < ATA < OPENPIC and VIA < GPIO < OPENPIC ---
	{
		MMIOBusReset();
		static const MMIODevice dbdma_dev = { "ata-dbdma", nullptr, fake_read, fake_write, nullptr };
		static const MMIODevice ata_dev = { "dev-ata", nullptr, fake_read, fake_write, nullptr };
		static const MMIODevice via_dev = { "via6522", nullptr, fake_read, fake_write, nullptr };
		static const MMIODevice gpio_dev = { "keylargo-gpio", nullptr, fake_read, fake_write, nullptr };
		static const MMIODevice pic_dev = { "openpic", nullptr, fake_read, fake_write, nullptr };
		static const MMIODevice ranked_custom = { "custom-ranked", nullptr, fake_read, fake_write, nullptr };
		const uint32_t kDbdma = 0xF3008800u;
		const uint32_t kAta = 0xF3020000u;
		const uint32_t kVia = 0xF3016000u;
		const uint32_t kGpio = 0xF3000060u;
		const uint32_t kPic = 0xF3040000u;
		const uint32_t kCustom = 0xF3070000u;

		CHECK(MMIOBusRegister(kDbdma, 0x100u, MMIO_TRAPPED, &dbdma_dev));
		CHECK(MMIOBusRegister(kAta, 0x200u, MMIO_TRAPPED, &ata_dev));
		CHECK(MMIOBusRegister(kVia, 0x2000u, MMIO_TRAPPED, &via_dev));
		CHECK(MMIOBusRegister(kGpio, 0x20u, MMIO_TRAPPED, &gpio_dev));
		CHECK(MMIOBusRegister(kPic, 0x40000u, MMIO_TRAPPED, &pic_dev));
		CHECK(MMIOBusRegisterRanked(kCustom, 0x100u, MMIO_TRAPPED, &ranked_custom, MMIO_LOCK_RANK_ALIAS));
		MMIOBusActivate();

		CHECK(MMIOBusRegionRank(MMIOBusLookup(kDbdma)) == MMIO_LOCK_RANK_DBDMA);
		CHECK(MMIOBusRegionRank(MMIOBusLookup(kAta)) == MMIO_LOCK_RANK_ATA);
		CHECK(MMIOBusRegionRank(MMIOBusLookup(kVia)) == MMIO_LOCK_RANK_VIA);
		CHECK(MMIOBusRegionRank(MMIOBusLookup(kGpio)) == MMIO_LOCK_RANK_GPIO);
		CHECK(MMIOBusRegionRank(MMIOBusLookup(kPic)) == MMIO_LOCK_RANK_OPENPIC);
		CHECK(MMIOBusRegionRank(MMIOBusLookup(kCustom)) == MMIO_LOCK_RANK_ALIAS);

		// Valid rank acquisitions: DBDMA -> ATA -> OPENPIC and VIA -> GPIO -> OPENPIC
		bool valid_dbdma_chain = false;
		CHECK(MMIOBusWithRegion(kDbdma, [](void *ok_out) {
			MMIOBusWithRegion(0xF3020000u, [](void *ok2) {
				MMIOBusWithRegion(0xF3040000u, [](void *ok3) {
					*static_cast<bool *>(ok3) = true;
				}, ok2);
			}, ok_out);
		}, &valid_dbdma_chain));
		CHECK(valid_dbdma_chain);

		bool valid_via_chain = false;
		CHECK(MMIOBusWithRegion(kVia, [](void *ok_out) {
			MMIOBusWithRegion(0xF3000060u, [](void *ok2) {
				MMIOBusWithRegion(0xF3040000u, [](void *ok3) {
					*static_cast<bool *>(ok3) = true;
				}, ok2);
			}, ok_out);
		}, &valid_via_chain));
		CHECK(valid_via_chain);

		// Also verify ALIAS -> ATA -> OPENPIC and shortcut DBDMA -> OPENPIC / VIA -> OPENPIC
		bool valid_alias_chain = false;
		CHECK(MMIOBusWithRegion(kCustom, [](void *ok_out) {
			MMIOBusWithRegion(0xF3020000u, [](void *ok2) {
				MMIOBusWithRegion(0xF3040000u, [](void *ok3) {
					*static_cast<bool *>(ok3) = true;
				}, ok2);
			}, ok_out);
		}, &valid_alias_chain));
		CHECK(valid_alias_chain);

#if NS_ENABLE_DIAGNOSTICS
		auto expect_rank_abort = [](uint32_t outer_addr, uint32_t inner_addr) {
			fflush(nullptr);
			pid_t pid = fork();
			assert(pid >= 0);
			if (pid == 0) {
				int devnull = open("/dev/null", O_WRONLY);
				if (devnull >= 0) {
					dup2(devnull, STDERR_FILENO);
					close(devnull);
				}
				uint32_t target = inner_addr;
				MMIOBusWithRegion(outer_addr, [](void *arg) {
					const uint32_t addr = *static_cast<const uint32_t *>(arg);
					MMIOBusWithRegion(addr, [](void *) {}, nullptr);
				}, &target);
				_exit(0);
			}
			int status = 0;
			assert(waitpid(pid, &status, 0) == pid);
			return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
		};

		// Inverted DBDMA < ATA < OPENPIC edges
		CHECK(expect_rank_abort(kAta, kDbdma));
		CHECK(expect_rank_abort(kPic, kAta));
		CHECK(expect_rank_abort(kPic, kDbdma));
		// Inverted VIA < GPIO < OPENPIC edges
		CHECK(expect_rank_abort(kGpio, kVia));
		CHECK(expect_rank_abort(kPic, kGpio));
		CHECK(expect_rank_abort(kPic, kVia));
		// Same-rank and recursive acquisitions
		CHECK(expect_rank_abort(kAta, kGpio));
		CHECK(expect_rank_abort(kDbdma, kVia));
		CHECK(expect_rank_abort(kAta, kAta));

		// Pinned region lock must also trap on inverted rank
		MMIOPinnedRegionLock ata_pin;
		CHECK(MMIOBusPinRegionLock(kAta, 0x200u, &ata_pin));
		fflush(nullptr);
		pid_t pin_pid = fork();
		assert(pin_pid >= 0);
		if (pin_pid == 0) {
			int devnull = open("/dev/null", O_WRONLY);
			if (devnull >= 0) {
				dup2(devnull, STDERR_FILENO);
				close(devnull);
			}
			MMIOBusWithRegion(kPic, [](void *arg) {
				const MMIOPinnedRegionLock *p = static_cast<const MMIOPinnedRegionLock *>(arg);
				MMIOBusTryPinnedRegion(*p, [](void *) {}, nullptr);
			}, &ata_pin);
			_exit(0);
		}
		int pin_status = 0;
		assert(waitpid(pin_pid, &pin_status, 0) == pin_pid);
		CHECK(WIFSIGNALED(pin_status) && WTERMSIG(pin_status) == SIGABRT);
#else
		// Release build: a rank violation must not cost the user the session. The
		// access completes, the lock is released again, and one line is logged
		// however often it repeats.
		int log_pipe[2];
		assert(pipe(log_pipe) == 0);
		fflush(nullptr);
		const int saved_stderr = dup(STDERR_FILENO);
		dup2(log_pipe[1], STDERR_FILENO);
		close(log_pipe[1]);
		int inner_runs = 0;
		struct Nest { uint32_t addr; int *runs; };
		const uint32_t inverted[][2] = {
			{kAta, kDbdma}, {kPic, kAta}, {kPic, kDbdma}, {kGpio, kVia},
			{kPic, kGpio}, {kPic, kVia}, {kAta, kGpio}, {kDbdma, kVia}
		};
		for (const auto &edge : inverted) {
			Nest nest = { edge[1], &inner_runs };
			MMIOBusWithRegion(edge[0], [](void *arg) {
				const Nest *n = static_cast<const Nest *>(arg);
				MMIOBusWithRegion(n->addr, [](void *runs) {
					++*static_cast<int *>(runs);
				}, n->runs);
			}, &nest);
		}
		MMIOPinnedRegionLock ata_pin;
		const bool pinned = MMIOBusPinRegionLock(kAta, 0x200u, &ata_pin);
		struct PinNest { MMIOPinnedRegionLock *pin; int *runs; } pin_nest = { &ata_pin, &inner_runs };
		MMIOBusWithRegion(kPic, [](void *arg) {
			const PinNest *n = static_cast<const PinNest *>(arg);
			MMIOBusTryPinnedRegion(*n->pin, [](void *runs) {
				++*static_cast<int *>(runs);
			}, n->runs);
		}, &pin_nest);
		dup2(saved_stderr, STDERR_FILENO);
		close(saved_stderr);
		char log[1024];
		const ssize_t logged = read(log_pipe[0], log, sizeof(log) - 1);
		close(log_pipe[0]);
		log[logged > 0 ? logged : 0] = '\0';
		CHECK(pinned);
		CHECK(inner_runs == 9);
		const char *first = strstr(log, "[MMIO-LOCK-RANK]");
		CHECK(first != nullptr);
		CHECK(strstr(first + 1, "[MMIO-LOCK-RANK]") == nullptr);
		// Every lock was released: a correctly ordered nest still works.
		bool still_ok = false;
		CHECK(MMIOBusWithRegion(kDbdma, [](void *ok) {
			MMIOBusWithRegion(0xF3040000u, [](void *ok2) { *static_cast<bool *>(ok2) = true; }, ok);
		}, &still_ok));
		CHECK(still_ok);
#endif
	}

	printf("RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
