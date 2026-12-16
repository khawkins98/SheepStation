/* Standalone unit test for mmio_machfault.cpp (M1 Task 6 Step 4, rev 2 finding C2).
 *
 * Exercises MMIOMachFaultDispatch() directly with a synthetic arm_thread_state64_t
 * (no Mach exception ports needed): a hand-assembled JIT memory-access word is placed
 * in a buffer, __pc points at it, and the device guest address is passed explicitly.
 *
 * PAC note: arm_thread_state64_get_pc / arm_thread_state64_set_pc_fptr are NOPs without
 * pointer-auth/entitlements in a standalone test (#if __has_feature(ptrauth_calls) is
 * false on the current M-series dev host), so raw __pc manipulation and the accessors
 * agree. We use the same accessors the implementation uses so they stay aligned.
 *
 * The undecodable-insn -> abort() branch is NOT in-process testable (it calls abort);
 * decode rejection of non-JIT forms is covered by test_a64_mmio_decode.cpp.
 *
 * Build: make -C SheepShaver/src/machine test_mmio_machfault
 */
#include "mmio_bus.h"
#include "a64_mmio_decode.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <mach/mach.h>
#include <mach/thread_status.h>

static int n_pass = 0;
#define CHECK(cond) do { assert(cond); n_pass++; } while (0)

// --- Fake device ---
static uint64_t dev_read_value;
static uint32_t dev_last_read_addr;  static unsigned dev_last_read_size;  static int dev_reads;
static uint32_t dev_last_write_addr; static unsigned dev_last_write_size; static uint64_t dev_last_write_val; static int dev_writes;
static uint32_t dev_last_read_pc;    static const char *dev_last_read_pc_kind;
static uint32_t dev_last_write_pc;   static const char *dev_last_write_pc_kind;

static uint64_t fake_read(void *, uint32_t addr, unsigned size)
{
	dev_last_read_addr = addr; dev_last_read_size = size; dev_reads++;
	dev_last_read_pc = ns_device_access_guest_pc(&dev_last_read_pc_kind);
	return dev_read_value;
}
static void fake_write(void *, uint32_t addr, unsigned size, uint64_t v)
{
	dev_last_write_addr = addr; dev_last_write_size = size; dev_last_write_val = v; dev_writes++;
	dev_last_write_pc = ns_device_access_guest_pc(&dev_last_write_pc_kind);
}

// Verbatim JIT encoding constants (ppc-codegen-aarch64.h:150-181):
//   enc(baseop, rt, rn, rm) = baseop | rm<<16 | rn<<5 | rt
static uint32_t enc(uint32_t baseop, unsigned rt, unsigned rn, unsigned rm)
{ return baseop | (rm << 16) | (rn << 5) | rt; }

#define DEV_BASE 0xF3012000u

// ---- #3174 hot-site counting: strong overrides of the JIT hooks ----
// mmio_machfault.cpp links weak stubs for these; defining them here lets the
// test drive the real counting table against a fake "code cache" and a
// scripted backpatcher, without a JIT.
static uint32_t fake_cache[1u << 18];           // 1 MiB of "generated code"
static uint64_t fake_generation = 1;
static int bp_calls, bp_refusal_next;
static uint32_t *bp_last_site;
static bool bp_raw_allowed = true;   // NS_JIT_MMIO_PATCH_RAW_LOAD as the JIT would latch it
static const void *pc_map_site = NULL;
static int pc_map_status = MMIO_SITE_PC_UNMAPPED;
static uint32_t pc_map_guest_pc = 0;
extern "C" int ppc_jit_mmio_site_guest_pc(const void *host_pc, uint32_t *out_guest_pc)
{
	if (pc_map_site && host_pc == pc_map_site) {
		if (out_guest_pc) *out_guest_pc = (pc_map_status == MMIO_SITE_PC_EXACT) ? pc_map_guest_pc : 0u;
		return pc_map_status;
	}
	if (out_guest_pc) *out_guest_pc = 0u;
	return MMIO_SITE_PC_UNMAPPED;
}
extern "C" bool ppc_jit_pc_in_cache(const void *pc)
{
	return (const uint32_t *)pc >= fake_cache &&
	       (const uint32_t *)pc < fake_cache + (sizeof fake_cache / 4);
}
extern "C" bool ppc_jit_backpatch_mmio(uint32_t *site, const A64MemAccess *acc, int *refusal,
                                       int *mode)
{
	bp_calls++;
	bp_last_site = site;
	if (bp_refusal_next) { *refusal = bp_refusal_next; return false; }
	// The shipped classifier decides the mode/refusal from the site's next word
	// (#3174), so this fixture measures the real swap-contract decision.
	const int m = A64MMIOPatchModeFor(acc, site[1], bp_raw_allowed, refusal);
	if (m == MMIO_PATCH_MODE_NONE) return false;
	if (mode) *mode = m;
	return true;
}
// Census owner hook: a fixed, recognisable owner so the census line can be checked.
extern "C" int ppc_jit_mmio_site_owner(const void *, uint32_t *block_pc, uint32_t *native_off,
                                       uint32_t *src_pc, uint32_t *src_op)
{
	*block_pc = 0x00f26000u; *native_off = 0x1a0u;
	*src_pc = 0x00f26068u; *src_op = 0x7c00042cu;   // lwbrx r0,0,r0 (op 31, xo 534)
	return 2;
}
extern "C" uint64_t ppc_jit_mmio_code_generation(void) { return fake_generation; }
static uint64_t fake_refusal_multi;
static uint64_t fake_refusal_any[MMIO_PATCH_REFUSED_COUNT];
extern "C" void ppc_jit_mmio_refusal_overlap_stats(uint64_t *multi,
                                                   uint64_t per_reason[MMIO_PATCH_REFUSED_COUNT])
{
	if (multi) *multi = fake_refusal_multi;
	if (per_reason) memcpy(per_reason, fake_refusal_any, sizeof fake_refusal_any);
}

// Test-only accessors (MACHINE_PROFILE_STANDALONE_TEST) in mmio_machfault.cpp.
extern uint64_t MMIOMachFaultRouteCountForTest(int route);
extern uint64_t MMIOMachFaultEvictionsForTest(void);
extern uint64_t MMIOMachFaultRecountedAfterEvictForTest(void);
extern uint64_t MMIOMachFaultStaleReclaimsForTest(void);
extern uint64_t MMIOMachFaultRawLoadPatchedForTest(void);
extern unsigned MMIOMachFaultSiteSetForTest(uintptr_t pc);
enum { R_PATCHED = 0, R_WARMING, R_TABLE_FULL, R_OUTSIDE, R_REFUSED };

#define ATA_FAKE_BASE 0xF3020000u
// STRH w1,[x19,w0,UXTW]: the 16-bit ATA Data write shape the installer hammers.
static const uint32_t STRH_W1 = 0x78204800u | (19u << 5) | 1u;

/* One store fault at `site`. Returns true if this fault patched (no device write);
 * otherwise checks the cold path delivered exactly one architectural write. */
static bool fault_store(uint32_t *site, uint32_t gaddr, uint16_t arch)
{
	*site = STRH_W1;
	arm_thread_state64_t ts;
	memset(&ts, 0, sizeof ts);
	arm_thread_state64_set_pc_fptr(ts, site);
	ts.__x[1] = __builtin_bswap16(arch);      // the JIT's REV16 already ran
	const int writes_before = dev_writes, calls_before = bp_calls;
	assert(MMIOMachFaultDispatch(gaddr, &ts));
	const bool patched = bp_calls != calls_before && !bp_refusal_next;
	if (patched) {
		// Patched: device untouched, PC unchanged (resume re-executes the BL).
		assert(dev_writes == writes_before);
		assert((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)site);
	} else {
		assert(dev_writes == writes_before + 1);
		assert(dev_last_write_addr == gaddr && dev_last_write_size == 2);
		assert(dev_last_write_val == arch);
		assert((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)site + 4);
	}
	n_pass++;
	return patched;
}

/* Faults until patched; returns the fault ordinal that patched, 0 if none in `limit`. */
static int faults_to_patch(uint32_t *site, int limit)
{
	for (int i = 1; i <= limit; i++)
		if (fault_store(site, ATA_FAKE_BASE, (uint16_t)(0x1200 + i)))
			return i;
	return 0;
}

/* Collect `n` distinct fake-cache sites that share `target`'s counter set
 * (reach policy) -- the "stale neighbourhood" the old table refused on. */
static int set_colliders(uint32_t *target, uint32_t **out, int n)
{
	const unsigned want = MMIOMachFaultSiteSetForTest((uintptr_t)target);
	int got = 0;
	for (size_t i = 0; i < sizeof fake_cache / 4 && got < n; i++) {
		uint32_t *p = &fake_cache[i];
		if (p != target && MMIOMachFaultSiteSetForTest((uintptr_t)p) == want)
			out[got++] = p;
	}
	return got;
}

static void test_site_counting_3174(void)
{
	CHECK(mmio_bus_active);

	// (1) Threshold kept: 7 cold writes, the 8th fault patches.
	MMIOMachFaultSetSitePolicy(true);
	CHECK(MMIOMachFaultSitePolicyReach());
	uint32_t *s1 = &fake_cache[100];
	CHECK(faults_to_patch(s1, 20) == 8);
	CHECK(bp_last_site == s1);
	CHECK(MMIOMachFaultRouteCountForTest(R_WARMING) == 7);
	CHECK(MMIOMachFaultRouteCountForTest(R_PATCHED) == 1);

	// (2) LEGACY reproduces #3174: eight dead sites fill the neighbourhood of a
	// new site, which then never reaches the threshold (table_full forever).
	MMIOMachFaultSetSitePolicy(false);
	uint32_t *target = &fake_cache[4096];                 // 16 KiB in
	for (int j = 1; j <= 8; j++)                          // same (pc>>2)&1023 slot
		CHECK(!fault_store(target + 1024 * j, ATA_FAKE_BASE, 0x5a5a));
	CHECK(faults_to_patch(target, 200) == 0);
	CHECK(MMIOMachFaultRouteCountForTest(R_TABLE_FULL) == 200);

	// LEGACY also leaks counts across a code-cache rewind: a site counted to 7
	// in the old generation patches on the FIRST fault of new code at the same
	// address (threshold bypassed).
	uint32_t *reused = &fake_cache[30000];
	CHECK(faults_to_patch(reused, 7) == 0);
	fake_generation++;                                    // cache rewound
	CHECK(faults_to_patch(reused, 1) == 1);

	// (3) REACH, same generation: eight dead sites in the target's set do not
	// block it; it patches on its 8th fault and the receipts say why.
	MMIOMachFaultSetSitePolicy(true);
	uint32_t *coll[8];
	CHECK(set_colliders(target, coll, 8) == 8);
	for (int j = 0; j < 8; j++)
		CHECK(!fault_store(coll[j], ATA_FAKE_BASE, 0x5a5a));
	CHECK(faults_to_patch(target, 200) == 8);
	CHECK(MMIOMachFaultEvictionsForTest() == 1);          // LRU dead collider displaced
	CHECK(MMIOMachFaultRecountedAfterEvictForTest() == 0); // dead collider never returned
	CHECK(MMIOMachFaultRouteCountForTest(R_TABLE_FULL) == 0);

	// (4) REACH across a rewind: the table was filled by the previous
	// generation (each collider counted to 7, one short of patching).  After the
	// flush a new site in the same set must still need a full 8 faults, and a
	// site at a REUSED address must not inherit its old count.
	MMIOMachFaultSetSitePolicy(true);
	uint32_t *t2 = &fake_cache[50000];
	uint32_t *c2[8];
	CHECK(set_colliders(t2, c2, 8) == 8);
	for (int j = 0; j < 8; j++)
		for (int k = 0; k < 7; k++)
			CHECK(!fault_store(c2[j], ATA_FAKE_BASE, 0x1111));
	fake_generation++;                                    // cache rewound
	CHECK(faults_to_patch(t2, 200) == 8);
	CHECK(MMIOMachFaultStaleReclaimsForTest() == 1);      // took a stale slot, not a live one
	CHECK(MMIOMachFaultEvictionsForTest() == 0);
	CHECK(MMIOMachFaultRecountedAfterEvictForTest() == 0);
	CHECK(faults_to_patch(c2[0], 200) == 8);              // reused address: no leak

	// (5) A refused patch keeps the cold path exact and names the reason on
	// every later fault; a later success frees the slot.
	MMIOMachFaultSetSitePolicy(true);
	uint32_t *s5 = &fake_cache[70000];
	bp_refusal_next = MMIO_PATCH_REFUSED_OUT_OF_RANGE;
	CHECK(faults_to_patch(s5, 12) == 0);                  // 7 warming + 5 refused
	CHECK(MMIOMachFaultRouteCountForTest(R_WARMING) == 7);
	CHECK(MMIOMachFaultRouteCountForTest(R_REFUSED + MMIO_PATCH_REFUSED_OUT_OF_RANGE) == 5);
	bp_refusal_next = MMIO_PATCH_REFUSED_REGISTRY_FULL;
	CHECK(faults_to_patch(s5, 1) == 0);
	CHECK(MMIOMachFaultRouteCountForTest(R_REFUSED + MMIO_PATCH_REFUSED_REGISTRY_FULL) == 1);
	bp_refusal_next = 0;
	CHECK(faults_to_patch(s5, 1) == 1);                   // count already past threshold

	// (6) Faults outside the code cache are counted as such, never patched.
	static uint32_t outside = 0;
	const int calls = bp_calls;
	CHECK(!fault_store(&outside, ATA_FAKE_BASE, 0x2222));
	CHECK(bp_calls == calls);
	CHECK(MMIOMachFaultRouteCountForTest(R_OUTSIDE) == 1);

	// The receipt line is well formed and its arithmetic closes.
	char line[1024];
	FILE *mem = fmemopen(line, sizeof line, "w");
	CHECK(mem);
	MMIOMachFaultReport(mem, "test");
	fclose(mem);
	CHECK(strstr(line, "[MMIO-SITE-PATCH] when=test policy=reach faults=15 patched=1 unpatched=14 "
	                   "warming=7 table_full=0 out_of_range=5 registry_full=1 ") != NULL);
	CHECK(strstr(line, " outside_cache=1 ") != NULL);
	CHECK(strstr(line, " evicted=0 recounted_after_evict=0 ") != NULL);
	CHECK(strstr(line, "[MMIO-SITE-REFUSAL-OVERLAP]") == NULL);

	// (7) #3209/#3221 starvation visibility: eight permanently refused sites
	// fill a set, and a ninth patchable site faults in the same set between
	// bursts of the eight refused sites.  Unlike dead-code eviction in (3),
	// evicted live sites return and restart from count 1 -> recounted_after_evict > 0.
	MMIOMachFaultSetSitePolicy(true);
	uint32_t *starved = &fake_cache[80000];
	uint32_t *refused_set[8];
	CHECK(set_colliders(starved, refused_set, 8) == 8);
	bp_refusal_next = MMIO_PATCH_REFUSED_OUT_OF_RANGE;
	for (int j = 0; j < 8; j++)
		CHECK(faults_to_patch(refused_set[j], 8) == 0);   // 8 permanently refused residents
	bp_refusal_next = 0;
	CHECK(!fault_store(starved, ATA_FAKE_BASE, 0x3333));  // fault 1: evicts refused_set[0]
	CHECK(MMIOMachFaultEvictionsForTest() == 1);
	CHECK(MMIOMachFaultRecountedAfterEvictForTest() == 0);
	bp_refusal_next = MMIO_PATCH_REFUSED_OUT_OF_RANGE;
	// Round-robin of the 8 refused sites: each displaced entry returns and
	// restarts from 1, and starved itself gets evicted along the way.
	for (int j = 0; j < 8; j++)
		CHECK(!fault_store(refused_set[j], ATA_FAKE_BASE, 0x4444));
	const uint64_t rc_before_starved = MMIOMachFaultRecountedAfterEvictForTest();
	CHECK(rc_before_starved == 8);                        // all 8 refused sites restarted once
	bp_refusal_next = 0;
	CHECK(!fault_store(starved, ATA_FAKE_BASE, 0x3333));  // starved returns -> restarts from 1
	CHECK(MMIOMachFaultRecountedAfterEvictForTest() == rc_before_starved + 1);
	// A code-cache rewind clears generation match: an evicted address in a new
	// generation must NOT count as recounted_after_evict.
	fake_generation++;
	CHECK(!fault_store(refused_set[0], ATA_FAKE_BASE, 0x4444));
	CHECK(MMIOMachFaultRecountedAfterEvictForTest() == rc_before_starved + 1);

	// Multi-reason refusal overlap receipt is emitted iff multi > 0.
	fake_refusal_multi = 3;
	memset(fake_refusal_any, 0, sizeof fake_refusal_any);
	fake_refusal_any[MMIO_PATCH_REFUSED_OUT_OF_RANGE] = 5;
	fake_refusal_any[MMIO_PATCH_REFUSED_SWAP_CONTRACT] = 3;
	mem = fmemopen(line, sizeof line, "w");
	CHECK(mem);
	MMIOMachFaultReport(mem, "test");
	fclose(mem);
	CHECK(strstr(line, " recounted_after_evict=9 ") != NULL);
	CHECK(strstr(line, "[MMIO-SITE-REFUSAL-OVERLAP] when=test multi=3 no_thunk=0 "
	                   "registry_full=0 out_of_range=5 swap_contract=3\n") != NULL);
	fake_refusal_multi = 0;
	memset(fake_refusal_any, 0, sizeof fake_refusal_any);
}


/* ---- #3174 byte-reversed loads ----
 * The JIT emits lwbrx as `LDR w1,[x19,wEA]` followed by a register MOV, with no
 * REV.  Before the change such a site was refused swap_contract on every fault
 * after the 8th (about 806k OpenPIC IACK reads per 9.2.2 install).  Here the
 * cold path must deliver the raw LDR image exactly once per fault, the 8th
 * fault must patch it as RAW_LOAD, and the value the thunk then delivers must
 * equal what the cold path delivered for the same device value. */
static const uint32_t LDR_W1 = 0xB8604800u | (19u << 5) | 1u;   // ldr w1,[x19,w0,uxtw]
static const uint32_t MOV_X0_X1 = 0xAA0103E0u;                  // mov x0,x1 (not a REV)
static const uint32_t REV_W1 = 0x5AC00800u | (1u << 5) | 1u;

/* Register x1 after the site AND the word after it have executed, given the
 * value placed in x1 at the site and whether that next word was NOPed. */
static uint64_t x1_after_next(uint64_t at_site, uint32_t next, bool next_nopped)
{
	if (!next_nopped && next == REV_W1) return __builtin_bswap32((uint32_t)at_site);
	return at_site;   // MOV x0,x1 leaves x1 alone
}

/* One load fault at `site` (next word already in place).  Returns true if it
 * patched; otherwise checks one device read at gaddr, width 4, and the raw image. */
static bool fault_load(uint32_t *site, uint32_t gaddr, uint32_t arch, uint64_t *injected)
{
	site[0] = LDR_W1;
	arm_thread_state64_t ts;
	memset(&ts, 0, sizeof ts);
	arm_thread_state64_set_pc_fptr(ts, site);
	ts.__x[1] = 0xDEADDEADDEADDEADull;
	dev_read_value = arch;
	const int reads_before = dev_reads, calls_before = bp_calls;
	const uint64_t patched_before = MMIOMachFaultRouteCountForTest(R_PATCHED);
	assert(MMIOMachFaultDispatch(gaddr, &ts));
	const bool patched = MMIOMachFaultRouteCountForTest(R_PATCHED) != patched_before;
	if (patched) {
		assert(bp_calls == calls_before + 1);
		assert(dev_reads == reads_before);                 // no device access on that fault
		assert(ts.__x[1] == 0xDEADDEADDEADDEADull);
		assert((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)site);
	} else {
		assert(dev_reads == reads_before + 1);
		assert(dev_last_read_addr == gaddr && dev_last_read_size == 4);
		assert(ts.__x[1] == __builtin_bswap32(arch));       // the LDR's image, zero-extended
		assert((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)site + 4);
		if (injected) *injected = ts.__x[1];
	}
	n_pass++;
	return patched;
}

static void test_raw_load_3174(void)
{
	const uint32_t arch = 0x12345678u, gaddr = ATA_FAKE_BASE + 0xa0;

	// (1) Raw-load on (default): 7 exact cold deliveries, the 8th fault patches.
	MMIOMachFaultSetSitePolicy(true);
	MMIOMachFaultSetRefusalCensus(false);
	MMIOMachFaultSetRawLoadPolicy(true);
	bp_raw_allowed = true;
	uint32_t *site = &fake_cache[90000];
	site[1] = MOV_X0_X1;
	uint64_t cold = 0;
	int patched_on = 0;
	for (int i = 1; i <= 20 && !patched_on; i++)
		if (fault_load(site, gaddr, arch, &cold)) patched_on = i;
	CHECK(patched_on == 8);
	CHECK(MMIOMachFaultRawLoadPatchedForTest() == 1);
	CHECK(MMIOMachFaultRouteCountForTest(R_REFUSED + MMIO_PATCH_REFUSED_SWAP_CONTRACT) == 0);
	CHECK(site[1] == MOV_X0_X1);                            // fixture patches nothing; see native lane

	// Hot/cold parity at the architectural boundary (x1 after the next word):
	// the RAW_LOAD thunk value with the MOV still running equals the cold path.
	const uint64_t hot = A64MMIOThunkLoadValue(arch, 2, MMIO_PATCH_MODE_RAW_LOAD);
	CHECK(x1_after_next(hot, MOV_X0_X1, false) == x1_after_next(cold, MOV_X0_X1, false));
	// Negative control: the pre-change convention (architectural value) on this
	// site gives the wrong-endian register and the comparison catches it.
	const uint64_t wrong = A64MMIOThunkLoadValue(arch, 2, MMIO_PATCH_MODE_NOP_SWAP);
	CHECK(x1_after_next(wrong, MOV_X0_X1, false) != x1_after_next(cold, MOV_X0_X1, false));
	// And the old contract still holds for an ordinary lwz site (REV follows):
	// NOP_SWAP value with the REV NOPed == cold raw image with the REV run.
	CHECK(x1_after_next(wrong, REV_W1, true) == x1_after_next(cold, REV_W1, false));

	// A paired-REV site still patches as NOP_SWAP, not counted as raw.
	uint32_t *lwz = &fake_cache[91000];
	lwz[1] = REV_W1;
	int patched_lwz = 0;
	for (int i = 1; i <= 20 && !patched_lwz; i++)
		if (fault_load(lwz, gaddr, arch, NULL)) patched_lwz = i;
	CHECK(patched_lwz == 8);
	CHECK(MMIOMachFaultRawLoadPatchedForTest() == 1);

	char line[4096];
	FILE *mem = fmemopen(line, sizeof line, "w");
	CHECK(mem);
	MMIOMachFaultReport(mem, "test");
	fclose(mem);
	CHECK(strstr(line, " swap_contract=0 ") != NULL);
	CHECK(strstr(line, " raw_load=on raw_load_patched=1\n") != NULL);
	CHECK(strstr(line, "[MMIO-REFUSAL-CENSUS]") == NULL);   // census off: no lines

	// (2) Rollback (NS_JIT_MMIO_PATCH_RAW_LOAD=0): the same site is refused
	// swap_contract on every fault past the threshold, each fault still exact,
	// and the census names the site, its next word and its guest instruction.
	MMIOMachFaultSetSitePolicy(true);
	MMIOMachFaultSetRefusalCensus(true);
	MMIOMachFaultSetRawLoadPolicy(false);
	bp_raw_allowed = false;
	uint32_t *off_site = &fake_cache[92000];
	off_site[1] = MOV_X0_X1;
	for (int i = 1; i <= 12; i++)
		CHECK(!fault_load(off_site, gaddr, arch, NULL));
	CHECK(MMIOMachFaultRouteCountForTest(R_WARMING) == 7);
	CHECK(MMIOMachFaultRouteCountForTest(R_REFUSED + MMIO_PATCH_REFUSED_SWAP_CONTRACT) == 5);
	CHECK(MMIOMachFaultRawLoadPatchedForTest() == 0);
	mem = fmemopen(line, sizeof line, "w");
	CHECK(mem);
	MMIOMachFaultReport(mem, "test");
	fclose(mem);
	CHECK(strstr(line, " swap_contract=5 ") != NULL);
	CHECK(strstr(line, " raw_load=off raw_load_patched=0\n") != NULL);
	CHECK(strstr(line, "[MMIO-REFUSAL-CENSUS] when=test sites=1/64 overflow_faults=0\n") != NULL);
	char want[256];
	snprintf(want, sizeof want, "[MMIO-REFUSAL-CENSUS] site=%p gen=%llu reason=swap_contract "
	         "refusals=5 op=load width=4 rt=1 insn=%08x next=%08x paired_swap=0 "
	         "ea_first=%08x ea_last=%08x block=00f26000+0x1a0 src=00f26068 src_op=7c00042c\n",
	         (void *)off_site, (unsigned long long)fake_generation, LDR_W1, MOV_X0_X1, gaddr, gaddr);
	CHECK(strstr(line, want) != NULL);
	MMIOMachFaultSetRefusalCensus(false);
	MMIOMachFaultSetRawLoadPolicy(true);
	bp_raw_allowed = true;
}

static void test_access_pc_3161(void)
{
	uint32_t *site = &fake_cache[95000];
	arm_thread_state64_t ts;
	const char *outside_kind = NULL;

	// (1) Exact mapping -> device read/write callbacks see exact guest PC and kind "fault".
	*site = enc(0xB8604800u, 1, 19, 0);   // LDR w1,[x19,w0,UXTW]
	pc_map_site = site;
	pc_map_status = MMIO_SITE_PC_EXACT;
	pc_map_guest_pc = 0x00F12348u;
	dev_last_read_pc = 0; dev_last_read_pc_kind = NULL;
	memset(&ts, 0, sizeof ts);
	arm_thread_state64_set_pc_fptr(ts, site);
	CHECK(MMIOMachFaultDispatch(DEV_BASE, &ts));
	CHECK(dev_last_read_pc == 0x00F12348u);
	CHECK(dev_last_read_pc_kind != NULL && strcmp(dev_last_read_pc_kind, "fault") == 0);
	CHECK(ns_device_access_guest_pc(&outside_kind) == 0 && strcmp(outside_kind, "none") == 0);

	// (2) Ambiguous mapping -> device callback sees pc=0 and kind="ambiguous".
	*site = enc(0xB8204800u, 1, 19, 0);   // STR w1,[x19,w0,UXTW]
	pc_map_status = MMIO_SITE_PC_AMBIGUOUS;
	pc_map_guest_pc = 0xDEADBEEFu;
	dev_last_write_pc = 0x11111111u; dev_last_write_pc_kind = NULL;
	memset(&ts, 0, sizeof ts);
	arm_thread_state64_set_pc_fptr(ts, site);
	CHECK(MMIOMachFaultDispatch(DEV_BASE, &ts));
	CHECK(dev_last_write_pc == 0u);
	CHECK(dev_last_write_pc_kind != NULL && strcmp(dev_last_write_pc_kind, "ambiguous") == 0);
	CHECK(ns_device_access_guest_pc(&outside_kind) == 0 && strcmp(outside_kind, "none") == 0);

	// (3) Unmapped site -> device callback sees pc=0 and kind="unmapped".
	pc_map_site = NULL;
	pc_map_status = MMIO_SITE_PC_UNMAPPED;
	dev_last_write_pc = 0x22222222u; dev_last_write_pc_kind = NULL;
	memset(&ts, 0, sizeof ts);
	arm_thread_state64_set_pc_fptr(ts, site);
	CHECK(MMIOMachFaultDispatch(DEV_BASE, &ts));
	CHECK(dev_last_write_pc == 0u);
	CHECK(dev_last_write_pc_kind != NULL && strcmp(dev_last_write_pc_kind, "unmapped") == 0);
	CHECK(ns_device_access_guest_pc(&outside_kind) == 0 && strcmp(outside_kind, "none") == 0);
}

int main()
{
#if defined(_STRUCT_ARM_THREAD_STATE64)
	uint32_t normalized = 0;
	const uintptr_t phys = 0x400000000000ull;
	const uintptr_t logical = 0x420000000000ull;
	const uintptr_t emu = 0x410000000000ull;
	CHECK(MMIOHostFaultGuestAddress(phys + DEV_BASE, phys, phys, logical, emu, &normalized));
	CHECK(normalized == DEV_BASE);
	CHECK(MMIOHostFaultGuestAddress(logical + DEV_BASE, logical, phys, logical, emu, &normalized));
	CHECK(normalized == DEV_BASE);
	CHECK(MMIOHostFaultGuestAddress(emu + DEV_BASE, emu, phys, logical, emu, &normalized));
	CHECK(normalized == DEV_BASE);
	CHECK(!MMIOHostFaultGuestAddress(0x430000000000ull + DEV_BASE,
	        0x430000000000ull, phys, logical, emu, &normalized));
	CHECK(!MMIOHostFaultGuestAddress(phys - 1, phys, phys, logical, emu, &normalized));
	CHECK(!MMIOHostFaultGuestAddress(phys + UINT32_MAX + 1ull,
	        phys, phys, logical, emu, &normalized));
	CHECK(!MMIOHostFaultGuestAddress(phys + DEV_BASE, phys,
	        phys, logical, emu, NULL));
	static const MMIODevice dev = { "scc-fake", 0, fake_read, fake_write, 0 };
	static const MMIODevice ata = { "ata-fake", 0, fake_read, fake_write, 0 };
	CHECK(MMIOBusRegister(DEV_BASE, 0x1000, MMIO_TRAPPED, &dev));
	CHECK(MMIOBusRegister(ATA_FAKE_BASE, 0x1000, MMIO_TRAPPED, &ata));
	MMIOBusActivate();
	CHECK(mmio_bus_active);

	arm_thread_state64_t ts;
	static uint32_t buf_wrong_base = 0;
	buf_wrong_base = enc(0xB8604800u, 1, 18, 0);  // Decodable, but not [x19,wEA].
	memset(&ts, 0, sizeof ts);
	arm_thread_state64_set_pc_fptr(ts, &buf_wrong_base);
	CHECK(!MMIOMachFaultDispatch(DEV_BASE, &ts));
	static uint32_t buf_shadow_base = 0;
	buf_shadow_base = enc(0xB8604800u, 1, 10, 0); // Selector-56 [x10,wEA].
	memset(&ts, 0, sizeof ts);
	arm_thread_state64_set_pc_fptr(ts, &buf_shadow_base);
	dev_read_value = 0x11223344u;
	CHECK(MMIOMachFaultDispatch(DEV_BASE, &ts));

	// (a) Word load: device yields architectural 0x12345678; impl re-swaps to raw BE
	// 0x78563412 and injects into __x[rt] (the JIT's REV will swap it back at pc+4).
	static uint32_t buf_ldw = 0; buf_ldw = enc(0xB8604800u, 1, 19, 0);  // LDR w1,[x19,w0,UXTW]
	memset(&ts, 0, sizeof ts);
	arm_thread_state64_set_pc_fptr(ts, &buf_ldw);
	ts.__x[2] = 0xCAFEBABEu;                 // sentinel in a valid (untouched) register
	dev_read_value = 0x12345678u; dev_reads = 0;
	CHECK(MMIOMachFaultDispatch(0xF3012002u, &ts));
	CHECK(dev_reads == 1 && dev_last_read_addr == 0xF3012002u && dev_last_read_size == 4);
	CHECK(ts.__x[1] == 0x78563412u);         // raw-BE injection (S2 endianness contract)
	CHECK((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)&buf_ldw + 4);
	CHECK(ts.__x[2] == 0xCAFEBABEu);         // other registers untouched

	// (b) Word store: REV already ran in the JIT, so __x[rt] holds raw BE; impl swaps
	// back to architectural before handing to the device.
	static uint32_t buf_stw = 0; buf_stw = enc(0xB8204800u, 1, 19, 0);  // STR w1,[x19,w0,UXTW]
	memset(&ts, 0, sizeof ts);
	arm_thread_state64_set_pc_fptr(ts, &buf_stw);
	ts.__x[1] = 0x78563412u;                 // raw BE in the source register
	dev_writes = 0;
	CHECK(MMIOMachFaultDispatch(0xF3012006u, &ts));
	CHECK(dev_writes == 1 && dev_last_write_addr == 0xF3012006u && dev_last_write_size == 4);
	CHECK(dev_last_write_val == 0x12345678u); // architectural value reached the device
	CHECK((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)&buf_stw + 4);

	// (c) rt==31 load (WZR): the device read is still dispatched, but no register is
	// written; PC still advances. Verify a valid sentinel register is untouched.
	static uint32_t buf_ld31 = 0; buf_ld31 = enc(0xB8604800u, 31, 19, 0);  // LDR wzr,[x19,w0,UXTW]
	memset(&ts, 0, sizeof ts);
	arm_thread_state64_set_pc_fptr(ts, &buf_ld31);
	ts.__x[2] = 0xCAFEBABEu;
	dev_reads = 0; dev_read_value = 0x11223344u;
	CHECK(MMIOMachFaultDispatch(0xF3012002u, &ts));
	CHECK(dev_reads == 1);                    // read dispatched despite discarded value
	CHECK(ts.__x[2] == 0xCAFEBABEu);          // no stray register write
	CHECK((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)&buf_ld31 + 4);

	// (d) Byte load: size_log2==0 => A64SwapForWidth is identity, no REV pairing, so
	// the device value is injected as-is.
	static uint32_t buf_ldb = 0; buf_ldb = enc(0x38604800u, 1, 19, 0);  // LDRB w1,[x19,w0,UXTW]
	memset(&ts, 0, sizeof ts);
	arm_thread_state64_set_pc_fptr(ts, &buf_ldb);
	dev_read_value = 0xA5u; dev_reads = 0;
	CHECK(MMIOMachFaultDispatch(0xF3012000u, &ts));
	CHECK(dev_reads == 1 && dev_last_read_size == 1);
	CHECK(ts.__x[1] == 0xA5u);                // injected as-is (no byte swap)
	CHECK((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)&buf_ldb + 4);

	// Telemetry: the fault path counted JIT faults on the region.
	int ri = MMIOBusLookup(0xF3012002u);
	char nm[32]; uint32_t base, size; MMIORegionStats st;
	CHECK(ri >= 0 && MMIOBusGetStats(ri, nm, &base, &size, &st));
	CHECK(st.jit_faults == 5 && st.reads == 4 && st.writes == 1);

	test_site_counting_3174();
	test_raw_load_3174();
	test_access_pc_3161();

	printf("RESULT: ALL PASS (%d checks)\n", n_pass);
#else
	printf("RESULT: ALL PASS (0 checks - not an arm64 host, dispatch is a no-op)\n");
#endif
	return 0;
}
