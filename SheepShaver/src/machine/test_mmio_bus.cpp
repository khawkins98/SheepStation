/* Standalone unit test for mmio_bus.cpp. Build: make -C SheepShaver/src/machine test */
#include "mmio_bus.h"
#include <assert.h>
#include <pthread.h>
#include <string.h>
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
	// Container first, then contained region (most-specific wins).
	CHECK(MMIOBusRegister(0xF3000000, 0x80000, MMIO_TRAPPED, &stub));
	CHECK(MMIOBusRegister(0xF3012000, 0x1000, MMIO_TRAPPED, &scc));
	// Partial overlap rejected.
	CHECK(!MMIOBusRegister(0xF307F000, 0x2000, MMIO_TRAPPED, &stub));
	MMIOBusActivate();
	CHECK(mmio_bus_active);
	CHECK(MMIOBusInRange(0xF3000000) && MMIOBusInRange(0xF307FFFF));
	CHECK(!MMIOBusInRange(0xF2FFFFFF) && !MMIOBusInRange(0xF3080000));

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

	// --- Idle-streak / sleep path: device whose reads always report "no work" ---
	static const MMIODevice lazy = { "idle-test", 0, fake_read, fake_write, always_idle };
	CHECK(MMIOBusRegister(0xF3020000, 0x1000, MMIO_TRAPPED, &lazy));   // contained in stub
	int r_lazy = MMIOBusLookup(0xF3020000);
	CHECK(r_lazy >= 0);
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

	// --- Reverse-direction containment: small region first, then its container ---
	static const MMIODevice inner = { "inner", 0, fake_read, fake_write, 0 };
	static const MMIODevice outer = { "outer", 0, fake_read, fake_write, 0 };
	CHECK(MMIOBusRegister(0xF3040000, 0x100, MMIO_TRAPPED, &inner));
	CHECK(MMIOBusRegister(0xF3040000, 0x1000, MMIO_TRAPPED, &outer));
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
	CHECK(MMIOBusRegister(0xF3060000, 0x100, MMIO_TRAPPED, &lazy));
	CHECK(MMIOBusTryPinnedRegion(pin, WR::fn, &token));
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
	static MMIOAliasDevice alias_state = { 0xE0000400u, 0xF3012000u, 0x100u };
	static const MMIODevice alias_dev = {
		"alias-test", &alias_state, MMIOAliasRead, MMIOAliasWrite, 0
	};
	CHECK(MMIOBusRegister(alias_state.alias_base, alias_state.size,
	                      MMIO_TRAPPED_SPARSE, &alias_dev));
	MMIOResolvedSpan alias_edge;
	CHECK(!MMIOBusResolveSpan(alias_state.alias_base + 0xff, 2, &alias_edge));
	MMIORegionStats target_before;
	CHECK(MMIOBusGetStats(r_scc, name, &base, &size, &target_before));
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
    unsigned occupied=0;
    while(MMIOBusGetStats(occupied,name,&base,&size,&st)) ++occupied;
    static const MMIODevice filler={"capacity-fixture",nullptr,fake_read,fake_write,nullptr};
    for(unsigned i=occupied;i<MMIO_MAX_REGIONS;++i)
        CHECK(MMIOBusRegister(0x100000+i*0x1000,0x100,MMIO_TRAPPED,&filler));
    FILE *capture=tmpfile();CHECK(capture);fflush(stderr);
    int saved=dup(STDERR_FILENO);CHECK(saved>=0);CHECK(dup2(fileno(capture),STDERR_FILENO)>=0);
    CHECK(!MMIOBusRegister(0x200000,0x100,MMIO_TRAPPED,&filler));
    fflush(stderr);CHECK(dup2(saved,STDERR_FILENO)>=0);close(saved);rewind(capture);
    char refusal[256]={};CHECK(fgets(refusal,sizeof refusal,capture));fclose(capture);
    CHECK(strstr(refusal,"registration refused: region capacity=")&&strstr(refusal,"device=capacity-fixture"));
    CHECK(MMIOBusLookup(0x200000)<0);

	printf("RESULT: ALL PASS (%d checks)\n", n_pass);
	return 0;
}
