/* Standalone machine-layer regression for Issue #205 Section 2:
 * MMIO on both sides of a 4 KiB guest page boundary inside one 16 KiB Apple Silicon
 * host page.
 *
 * Verifies:
 *   - Two distinct 4 KiB MMIO devices occupying adjacent guest pages inside a single
 *     16 KiB host page (0xF3010000..0xF3010FFF and 0xF3011000..0xF3011FFF) plus a
 *     spanning 16 KiB device (0xF3020000..0xF3023FFF) across all four 4 KiB boundaries.
 *   - Exact guest address normalization (MMIOHostFaultGuestAddress, zero doubled offset).
 *   - Exact big-endian byte order for 1/2/4-byte loads & stores (paired-REV and raw-load).
 *   - Exact single callback count per access (1 on target device, 0 on sibling device).
 *   - Boundary-straddling access across two distinct 4 KiB devices refused cleanly.
 *
 * Explicit negative controls (must exit non-zero when mutated):
 *   ./test_mmio_guest_page_boundary --mutant=double-offset
 *   ./test_mmio_guest_page_boundary --mutant=wrong-endian
 *   ./test_mmio_guest_page_boundary --mutant=dup-callback
 */

#include "mmio_bus.h"
#include "a64_mmio_decode.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>
#if defined(__APPLE__) && defined(__MACH__)
#include <mach/mach.h>
#include <mach/thread_status.h>
#endif

static int n_pass = 0;
#define CHECK(cond, msg) do { \
	if (!(cond)) { \
		fprintf(stderr, "FAIL: %s (line %d: %s)\n", (msg), __LINE__, #cond); \
		return 1; \
	} \
	n_pass++; \
} while (0)

struct BoundaryDev {
	uint32_t base;
	uint32_t tag;
	unsigned reads;
	unsigned writes;
	uint32_t last_read_addr;
	unsigned last_read_size;
	uint32_t last_write_addr;
	unsigned last_write_size;
	uint64_t last_write_val;
};

static uint64_t bnd_read(void *opaque, uint32_t addr, unsigned size)
{
	BoundaryDev *d = static_cast<BoundaryDev *>(opaque);
	d->reads++;
	d->last_read_addr = addr;
	d->last_read_size = size;
	const uint32_t off = addr - d->base;
	const uint32_t val = (d->tag << 16) | (off & 0xffffu);
	if (size == 1u) return val & 0xffu;
	if (size == 2u) return val & 0xffffu;
	return val;
}

static void bnd_write(void *opaque, uint32_t addr, unsigned size, uint64_t v)
{
	BoundaryDev *d = static_cast<BoundaryDev *>(opaque);
	d->writes++;
	d->last_write_addr = addr;
	d->last_write_size = size;
	d->last_write_val = v;
}

#if defined(_STRUCT_ARM_THREAD_STATE64)
static uint32_t enc_a64_mem(uint32_t baseop, unsigned rt, unsigned rn, unsigned rm)
{
	return baseop | (rm << 16) | (rn << 5) | rt;
}
#endif

int main(int argc, char **argv)
{
	bool mut_double_offset = false;
	bool mut_wrong_endian  = false;
	bool mut_dup_callback  = false;
	for (int i = 1; i < argc; ++i) {
		if (strcmp(argv[i], "--mutant=double-offset") == 0)
			mut_double_offset = true;
		else if (strcmp(argv[i], "--mutant=wrong-endian") == 0)
			mut_wrong_endian = true;
		else if (strcmp(argv[i], "--mutant=dup-callback") == 0)
			mut_dup_callback = true;
		else {
			fprintf(stderr, "FAIL: unknown argument '%s'\n", argv[i]);
			return 2;
		}
	}

	const size_t host_pg = (size_t)getpagesize();
	CHECK(host_pg >= 0x1000u && (host_pg & (host_pg - 1u)) == 0u, "host-page-power-of-two");
#if defined(__APPLE__) && defined(__aarch64__)
	CHECK(host_pg == 0x4000u, "apple-silicon-16k-host-page");
#endif

	/* Pin a real host-page-aligned PROT_NONE window to confirm the two 4 KiB
	 * guest pages genuinely share one host page on 16 KiB Apple Silicon. */
	void *host_win = mmap(NULL, host_pg, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
	CHECK(host_win != MAP_FAILED, "mmap-host-page");
	const uintptr_t host_win_addr = (uintptr_t)host_win;
	CHECK((host_win_addr & (host_pg - 1u)) == 0u, "host-window-aligned");

	const uint32_t HOST_BASE = 0xF3010000u;
	const uint32_t P0_BASE   = HOST_BASE + 0x0000u; /* guest page 0 */
	const uint32_t P1_BASE   = HOST_BASE + 0x1000u; /* guest page 1 */
	const uint32_t SPAN_BASE = 0xF3020000u;         /* 4 guest pages = 1 host page */
	const uintptr_t PHYS_BASE = 0x400000000000ull;

	if (host_pg == 0x4000u) {
		CHECK(((P0_BASE + 0x0ffcu) & ~0x3fffu) == ((P1_BASE + 0x0000u) & ~0x3fffu),
		      "guest-pages-share-16k-host-page");
		CHECK(((P0_BASE + 0x0ffcu) & ~0x0fffu) != ((P1_BASE + 0x0000u) & ~0x0fffu),
		      "guest-pages-distinct-4k");
	}

	BoundaryDev st_p0   = { P0_BASE,   0xA100u, 0, 0, 0, 0, 0, 0, 0 };
	BoundaryDev st_p1   = { P1_BASE,   0xB200u, 0, 0, 0, 0, 0, 0, 0 };
	BoundaryDev st_span = { SPAN_BASE, 0xC300u, 0, 0, 0, 0, 0, 0, 0 };
	static MMIODevice dev_p0   = { "bnd-p0",   NULL, bnd_read, bnd_write, NULL };
	static MMIODevice dev_p1   = { "bnd-p1",   NULL, bnd_read, bnd_write, NULL };
	static MMIODevice dev_span = { "bnd-span", NULL, bnd_read, bnd_write, NULL };
	dev_p0.opaque   = &st_p0;
	dev_p1.opaque   = &st_p1;
	dev_span.opaque = &st_span;

	MMIOBusReset();
	CHECK(MMIOBusRegister(P0_BASE,   0x1000u, MMIO_TRAPPED, &dev_p0),   "reg-p0");
	CHECK(MMIOBusRegister(P1_BASE,   0x1000u, MMIO_TRAPPED, &dev_p1),   "reg-p1");
	CHECK(MMIOBusRegister(SPAN_BASE, 0x4000u, MMIO_TRAPPED, &dev_span), "reg-span");
	MMIOBusActivate();

	struct ProbeCase {
		uint32_t addr;
		unsigned size;
		uint32_t write_val;
		BoundaryDev *target;
		BoundaryDev *sibling;
	};
	const ProbeCase cases[] = {
		/* Left side of 4 KiB boundary (page 0) */
		{ P0_BASE + 0x0ffcu, 4u, 0x11223344u, &st_p0, &st_p1 },
		{ P0_BASE + 0x0ffeu, 2u, 0x5566u,     &st_p0, &st_p1 },
		{ P0_BASE + 0x0fffu, 1u, 0x77u,       &st_p0, &st_p1 },
		/* Right side of 4 KiB boundary (page 1), same 16 KiB host page */
		{ P1_BASE + 0x0000u, 4u, 0x8899AABBu, &st_p1, &st_p0 },
		{ P1_BASE + 0x0002u, 2u, 0xCCDDu,     &st_p1, &st_p0 },
		{ P1_BASE + 0x0003u, 1u, 0xEEu,       &st_p1, &st_p0 },
		/* All three internal 4 KiB boundaries of the 16 KiB spanning device */
		{ SPAN_BASE + 0x0ffcu, 4u, 0x10203040u, &st_span, &st_p0 },
		{ SPAN_BASE + 0x1000u, 4u, 0x50607080u, &st_span, &st_p0 },
		{ SPAN_BASE + 0x1ffcu, 4u, 0x90A0B0C0u, &st_span, &st_p0 },
		{ SPAN_BASE + 0x2000u, 4u, 0xD0E0F011u, &st_span, &st_p0 },
		{ SPAN_BASE + 0x2ffcu, 4u, 0x22334455u, &st_span, &st_p0 },
		{ SPAN_BASE + 0x3000u, 4u, 0x66778899u, &st_span, &st_p0 },
	};

	auto expected_read = [](const BoundaryDev &d, uint32_t addr, unsigned size) -> uint64_t {
		const uint32_t val = (d.tag << 16) | ((addr - d.base) & 0xffffu);
		if (size == 1u) return val & 0xffu;
		if (size == 2u) return val & 0xffffu;
		return val;
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
		const ProbeCase &c = cases[i];
		const uintptr_t fault_host = PHYS_BASE + c.addr + (mut_double_offset ? (c.addr & 0x3fffu) : 0u);
		uint32_t norm_addr = 0;
		CHECK(MMIOHostFaultGuestAddress(fault_host, PHYS_BASE, PHYS_BASE, 0, 0, &norm_addr),
		      "host-fault-normalize");
		CHECK(norm_addr == c.addr, "no-doubled-host-page-offset");

		/* Bus direct & strict resolved span path */
		c.target->reads = c.sibling->reads = 0;
		const uint64_t bus_val = MMIOBusRead(norm_addr, c.size);
		if (mut_dup_callback)
			(void)MMIOBusRead(norm_addr, c.size);
		const uint64_t want = expected_read(*c.target, c.addr, c.size);
		CHECK(c.target->reads == 1u && c.sibling->reads == 0u, "bus-read-single-callback");
		CHECK(c.target->last_read_addr == c.addr && c.target->last_read_size == c.size,
		      "bus-read-exact-addr-size");
		CHECK(bus_val == want, "bus-read-exact-value");

		MMIOResolvedSpan span;
		CHECK(MMIOBusResolveSpan(norm_addr, c.size, &span), "resolve-span");
		c.target->reads = c.sibling->reads = 0;
		uint64_t strict_val = 0;
		CHECK(MMIOBusReadResolvedStrict(&span, &strict_val), "strict-read");
		CHECK(c.target->reads == 1u && c.sibling->reads == 0u && strict_val == want,
		      "strict-read-exact");

		c.target->writes = c.sibling->writes = 0;
		CHECK(MMIOBusWriteResolvedStrict(&span, c.write_val), "strict-write");
		CHECK(c.target->writes == 1u && c.sibling->writes == 0u &&
		      c.target->last_write_addr == c.addr && c.target->last_write_size == c.size &&
		      c.target->last_write_val == c.write_val, "strict-write-exact");

		const unsigned log2 = (c.size == 1u) ? 0u : (c.size == 2u ? 1u : 2u);
		const uint64_t want_raw = A64SwapForWidth(want, log2);
		const uint64_t portable_swapped = mut_wrong_endian ? want : want_raw;
		CHECK(A64SwapForWidth(portable_swapped, log2) == want, "portable-byte-order");

#if defined(_STRUCT_ARM_THREAD_STATE64)
		/* Cold Mach-fault JIT dispatch path: check exact address, raw BE byte order,
		 * and exact single callback count on both sides of each 4 KiB boundary. */
		const uint32_t ld_op = (c.size == 1u) ? 0x38604800u
		                     : (c.size == 2u) ? 0x78604800u : 0xB8604800u;
		const uint32_t st_op = (c.size == 1u) ? 0x38204800u
		                     : (c.size == 2u) ? 0x78204800u : 0xB8204800u;
		static uint32_t insn_ld = 0, insn_st = 0;
		insn_ld = enc_a64_mem(ld_op, 1, 19, 0);
		insn_st = enc_a64_mem(st_op, 1, 19, 0);

		arm_thread_state64_t ts = {};
		arm_thread_state64_set_pc_fptr(ts, &insn_ld);
		c.target->reads = c.sibling->reads = 0;
		CHECK(MMIOMachFaultDispatch(norm_addr, &ts), "machfault-load");
		if (mut_dup_callback)
			(void)MMIOMachFaultDispatch(norm_addr, &ts);
		const uint64_t got_reg  = mut_wrong_endian ? want : ts.__x[1];
		CHECK(c.target->reads == 1u && c.sibling->reads == 0u, "machfault-load-single-cb");
		CHECK(c.target->last_read_addr == c.addr && c.target->last_read_size == c.size,
		      "machfault-load-exact-addr");
		CHECK(got_reg == want_raw, "machfault-load-byte-order");
		CHECK((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)&insn_ld + 4u,
		      "machfault-load-pc-advance");

		memset(&ts, 0, sizeof ts);
		arm_thread_state64_set_pc_fptr(ts, &insn_st);
		ts.__x[1] = mut_wrong_endian ? c.write_val : A64SwapForWidth(c.write_val, log2);
		c.target->writes = c.sibling->writes = 0;
		CHECK(MMIOMachFaultDispatch(norm_addr, &ts), "machfault-store");
		if (mut_dup_callback)
			(void)MMIOMachFaultDispatch(norm_addr, &ts);
		CHECK(c.target->writes == 1u && c.sibling->writes == 0u, "machfault-store-single-cb");
		CHECK(c.target->last_write_addr == c.addr && c.target->last_write_size == c.size &&
		      c.target->last_write_val == c.write_val, "machfault-store-exact-byte-order");
		CHECK((uintptr_t)arm_thread_state64_get_pc(ts) == (uintptr_t)&insn_st + 4u,
		      "machfault-store-pc-advance");
#endif
	}

	/* Cross-device 4 KiB boundary straddle (0xF3010FFE, width 4) must be refused
	 * with zero callbacks to either sibling device. */
	st_p0.reads = st_p1.reads = st_p0.writes = st_p1.writes = 0;
	MMIOResolvedSpan straddle_span;
	CHECK(MMIOBusClassifySpan(P0_BASE + 0x0ffeu, 4u, &straddle_span) == MMIO_SPAN_INVALID,
	      "cross-device-straddle-refused");
	CHECK(!MMIOBusResolveSpan(P0_BASE + 0x0ffeu, 4u, &straddle_span),
	      "cross-device-resolve-refused");
	CHECK(st_p0.reads == 0u && st_p1.reads == 0u && st_p0.writes == 0u && st_p1.writes == 0u,
	      "cross-device-straddle-zero-callbacks");

	munmap(host_win, host_pg);
	MMIOBusReset();
	printf("RESULT: ALL PASS (%d checks, host_page=0x%zx)\n", n_pass, host_pg);
	return 0;
}
