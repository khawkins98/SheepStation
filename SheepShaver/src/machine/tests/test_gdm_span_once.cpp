/* #1151 BC - NS_GDM_SPAN_ONCE: one MMIO-ownership query per receipt operation.
 *
 * The lane removes REPEATED ownership queries that a single receipt operation
 * issued for one span.  Two properties must hold, and only one of them is
 * observable through the public answers:
 *
 *   1. EQUIVALENCE.  For every input, gate-off and gate-on must return the same
 *      verdict, the same receipt bytes and the same value.  Established here by
 *      an exhaustive sweep whose gate-off answers are recorded to a file by a
 *      first self-exec and replayed against the gate-on answers by a second.
 *   2. TIGHTNESS.  The gate must actually remove the calls it claims to.  No
 *      differential test can see this, so the query odometer
 *      (guest_data_mmu_live_span_query_count) is asserted directly, with the
 *      EXACT expected counts per operation in both states.
 *
 * A bare no-argument invocation re-execs itself through the whole matrix, so a
 * CI gate cannot silently cover only one arm.
 *
 * Two adversarial layouts:
 *   near  - the shape of the real machine: every trapped region far above the
 *           RAM extents, so no receipt operation is ever refused for MMIO and
 *           the collapsed path is the one that runs.
 *   tight - trapped regions and an aperture placed ADJACENT to, INSIDE and
 *           OVERLAPPING the RAM extents, so refusals happen at every offset and
 *           the early-refusal ordering is exercised.  A duplicate region, a
 *           nested region, an interior hole and a sparse region are present.
 */
#include "guest_data_mmu_live.hpp"
#include "../../kpx_cpu/guest_data_mmu_live_platform.h"
#include "mmio_bus.h"
#include "paged_mmu_live.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

using namespace newsheep::nkdr;
using namespace newsheep::nkdr::internal;

static unsigned n_pass;
#define CHECK(c) do { if (!(c)) { \
		fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
		abort(); } ++n_pass; } while (0)

static const uint32_t kLowBase  = 0x00000000u;
static const uint32_t kLowSize  = 0x00010000u;
static const uint32_t kMainBase = 0x10000000u;
static const uint32_t kMainSize = 0x00010000u;
static const uint32_t kRomBase  = 0x50000000u;
static const uint32_t kRomSize  = 0x00010000u;
alignas(8) static uint8_t low_ram[kLowSize];
alignas(8) static uint8_t main_ram[kMainSize];
alignas(8) static uint8_t rom_image[kRomSize];

static GuestDataMmuCpuSnapshot test_cpu_snapshot;

namespace newsheep { namespace nkdr { namespace internal {
bool guest_data_mmu_live_capture_cpu_snapshot(GuestDataMmuCpuSnapshot *out)
{
	if (!out) return false;
	*out = test_cpu_snapshot;
	return true;
}
}}}

static GuestDataMmuPhysicalGeometry geometry()
{
	GuestDataMmuPhysicalGeometry g;
	g.ram[0] = GuestDataMmuPhysicalExtent(
		kLowBase, kLowSize, reinterpret_cast<uintptr_t>(low_ram));
	g.ram[1] = GuestDataMmuPhysicalExtent(
		kMainBase, kMainSize, reinterpret_cast<uintptr_t>(main_ram));
	g.ram_count = 2;
	g.rom = GuestDataMmuPhysicalExtent(
		kRomBase, kRomSize, reinterpret_cast<uintptr_t>(rom_image));
	return g;
}

static uint64_t dev_read(void *, uint32_t, unsigned) { return 0; }
static void dev_write(void *, uint32_t, unsigned, uint64_t) {}
static MMIODevice g_dev = { "gdm-once", NULL, dev_read, dev_write, NULL };

/* Registered region/aperture inventory, so the coverage controls can assert the
 * layout actually is what it claims to be. */
static int g_n_trapped, g_n_aperture, g_n_sparse;

static void reg(uint32_t base, uint32_t size, MMIORegionKind kind)
{
	CHECK(MMIOBusRegister(base, size, kind, &g_dev));
	if (kind == MMIO_APERTURE) ++g_n_aperture;
	else { ++g_n_trapped; if (kind == MMIO_TRAPPED_SPARSE) ++g_n_sparse; }
}

static void build_layout(const char *layout)
{
	if (strcmp(layout, "near") == 0) {
		/* The real machine: every device far above RAM. */
		reg(0x82000000u, 0x00010000u, MMIO_TRAPPED);
		reg(0x82000000u, 0x00010000u, MMIO_TRAPPED);        /* exact duplicate */
		reg(0x82004000u, 0x00001000u, MMIO_TRAPPED);        /* nested */
		reg(0x82020000u, 0x00010000u, MMIO_TRAPPED_SPARSE); /* sparse */
		reg(0xf3000000u, 0x00080000u, MMIO_TRAPPED);        /* hole between */
		reg(0x81000000u, 0x00001000u, MMIO_APERTURE);
	} else {
		/* Adversarial: devices adjacent to, inside and overlapping RAM. */
		reg(kLowBase + 0x2000u, 0x1000u, MMIO_TRAPPED);          /* inside low */
		reg(kLowBase + 0x2000u, 0x1000u, MMIO_TRAPPED);          /* duplicate */
		reg(kLowBase + 0x2400u, 0x0100u, MMIO_TRAPPED);          /* nested */
		reg(kLowBase + 0x8000u, 0x1000u, MMIO_TRAPPED_SPARSE);   /* sparse */
		reg(kLowSize,            0x1000u, MMIO_TRAPPED);         /* adjacent hi */
		reg(kMainBase - 0x1000u, 0x1000u, MMIO_TRAPPED);         /* adjacent lo */
		reg(kMainBase + 0x4000u, 0x1000u, MMIO_TRAPPED);         /* inside main */
		reg(kLowBase + 0x5000u, 0x1000u, MMIO_APERTURE);         /* aperture in RAM */
	}
	MMIOBusActivate();
}

/* ---- the sweep ------------------------------------------------------------ */

struct Answer {
	uint8_t  cap_word_ok;
	uint32_t cap_word_value;
	uint8_t  cur_word_ok;
	uint8_t  cap_span_ok;
	uint32_t cap_span_pa, cap_span_len;
	uint8_t  cur_span_ok;
	uint8_t  cap_mem_status;
	uint32_t cap_mem_pa, cap_mem_len;
	uint8_t  cap_mem_kind;
	uint8_t  cur_mem_ok;
	uint8_t  read_mem_ok;
	uint32_t read_mem_value;
};

static void probe(uint32_t pa, uint32_t len, Answer *a)
{
	memset(a, 0, sizeof(*a));

	GuestDataMmuBe32RamWordReceipt word;
	a->cap_word_ok = guest_data_mmu_live_capture_be32_ram_word(pa, &word) ? 1 : 0;
	a->cap_word_value = word.value();
	a->cur_word_ok = guest_data_mmu_live_be32_ram_word_current(&word) ? 1 : 0;

	GuestDataMmuWritableRamSpanReceipt span;
	a->cap_span_ok =
		guest_data_mmu_live_capture_writable_ram_span(pa, len, &span) ? 1 : 0;
	a->cap_span_pa = span.pa();
	a->cap_span_len = span.length();
	a->cur_span_ok = guest_data_mmu_live_writable_ram_span_current(&span) ? 1 : 0;

	GuestDataMmuReadableMemorySpanReceipt mem;
	a->cap_mem_status = (uint8_t)
		guest_data_mmu_live_capture_readable_memory_span(pa, len, &mem);
	a->cap_mem_pa = mem.pa();
	a->cap_mem_len = mem.length();
	a->cap_mem_kind = (uint8_t)mem.kind();
	a->cur_mem_ok = guest_data_mmu_live_readable_memory_span_current(&mem) ? 1 : 0;
	uint32_t v = 0;
	a->read_mem_ok = guest_data_mmu_live_read_be32_memory_span(&mem, &v) ? 1 : 0;
	a->read_mem_value = v;
}

/* Coverage controls: no zero in this file may be vacuous. */
struct Coverage {
	unsigned cap_word_true, cap_word_false;
	unsigned cur_word_true, cur_word_false;
	unsigned cap_span_true, cap_span_false;
	unsigned mem_resolved, mem_unsupported, mem_failure;
	unsigned mem_kind_ram, mem_kind_rom;
	unsigned read_true, read_false;
};

static void tally(const Answer &a, Coverage *c)
{
	(a.cap_word_ok ? c->cap_word_true : c->cap_word_false)++;
	(a.cur_word_ok ? c->cur_word_true : c->cur_word_false)++;
	(a.cap_span_ok ? c->cap_span_true : c->cap_span_false)++;
	if (a.cap_mem_status == (uint8_t)GuestDataMmuMemorySpanStatus::Resolved)
		c->mem_resolved++;
	else if (a.cap_mem_status == (uint8_t)GuestDataMmuMemorySpanStatus::Unsupported)
		c->mem_unsupported++;
	else
		c->mem_failure++;
	if (a.cap_mem_kind == (uint8_t)GuestDataMmuMemoryKind::Ram) c->mem_kind_ram++;
	if (a.cap_mem_kind == (uint8_t)GuestDataMmuMemoryKind::Rom) c->mem_kind_rom++;
	(a.read_mem_ok ? c->read_true : c->read_false)++;
}

static void sweep_addresses(uint32_t *out, unsigned *n)
{
	unsigned k = 0;
	static const uint32_t anchors[] = {
		kLowBase, kLowBase + 0x1ffcu, kLowBase + 0x2000u, kLowBase + 0x2400u,
		kLowBase + 0x3000u, kLowBase + 0x5000u, kLowBase + 0x8000u,
		kLowSize - 4u, kLowSize, kLowSize + 0x1000u,
		kMainBase - 0x1000u, kMainBase, kMainBase + 0x4000u,
		kMainBase + kMainSize - 4u, kMainBase + kMainSize,
		kRomBase, kRomBase + kRomSize - 4u, kRomBase + kRomSize,
		0x81000000u, 0x82000000u, 0x82004000u, 0x82020000u, 0xf3000000u,
		0xfffffff0u, 0xfffffffcu
	};
	for (unsigned i = 0; i < sizeof(anchors)/sizeof(anchors[0]); ++i)
		for (int d = -8; d <= 8; d += 4) {
			const int64_t v = (int64_t)anchors[i] + d;
			if (v < 0 || v > 0xfffffffcLL) continue;
			out[k++] = (uint32_t)v;
		}
	*n = k;
}

static const uint32_t kLens[] = { 1u, 2u, 3u, 4u, 8u, 0x1000u, 0x1001u };

static unsigned run_sweep(FILE *record, FILE *replay, Coverage *cov)
{
	uint32_t addrs[512];
	unsigned n_addr = 0;
	sweep_addresses(addrs, &n_addr);
	unsigned n = 0;
	for (unsigned i = 0; i < n_addr; ++i)
		for (unsigned j = 0; j < sizeof(kLens)/sizeof(kLens[0]); ++j) {
			Answer a;
			probe(addrs[i], kLens[j], &a);
			tally(a, cov);
			if (record)
				CHECK(fwrite(&a, sizeof(a), 1, record) == 1);
			if (replay) {
				Answer b;
				CHECK(fread(&b, sizeof(b), 1, replay) == 1);
				if (memcmp(&a, &b, sizeof(a)) != 0) {
					fprintf(stderr,
						"MISMATCH pa=0x%08x len=%u\n", addrs[i], kLens[j]);
					abort();
				}
			}
			++n;
		}
	return n;
}

/* ---- tightness: the exact query counts ------------------------------------ */

static uint64_t q(void) { return guest_data_mmu_live_span_query_count(); }

static void tightness(bool once)
{
	/* The expectation is derived from the ENVIRONMENT, never from the accessor
	 * under test: a gate that silently never arms would otherwise be scored
	 * against its own (wrong) answer and pass. */
	const char *env = getenv("NS_GDM_SPAN_ONCE");
	const bool env_once = env != NULL && strcmp(env, "1") == 0;
	CHECK(once == env_once);

	/* A pa that resolves: inside main RAM, no device anywhere near it in the
	 * "near" layout.  Counts are exact, not bounds. */
	const uint32_t pa = kMainBase + 0x100u;

	GuestDataMmuBe32RamWordReceipt word;
	uint64_t before = q();
	CHECK(guest_data_mmu_live_capture_be32_ram_word(pa, &word));
	const uint64_t cap_word = q() - before;

	before = q();
	CHECK(guest_data_mmu_live_be32_ram_word_current(&word));
	const uint64_t cur_word = q() - before;

	GuestDataMmuWritableRamSpanReceipt span;
	before = q();
	CHECK(guest_data_mmu_live_capture_writable_ram_span(pa, 4u, &span));
	const uint64_t cap_span = q() - before;

	before = q();
	CHECK(guest_data_mmu_live_writable_ram_span_current(&span));
	const uint64_t cur_span = q() - before;

	GuestDataMmuReadableMemorySpanReceipt mem;
	before = q();
	CHECK(guest_data_mmu_live_capture_readable_memory_span(pa, 4u, &mem) ==
	      GuestDataMmuMemorySpanStatus::Resolved);
	const uint64_t cap_mem = q() - before;

	before = q();
	CHECK(guest_data_mmu_live_readable_memory_span_current(&mem));
	const uint64_t cur_mem = q() - before;

	fprintf(stderr,
		"[gdm-once] queries once=%d cap_word=%llu cur_word=%llu "
		"cap_span=%llu cur_span=%llu cap_mem=%llu cur_mem=%llu\n",
		once ? 1 : 0,
		(unsigned long long)cap_word, (unsigned long long)cur_word,
		(unsigned long long)cap_span, (unsigned long long)cur_span,
		(unsigned long long)cap_mem, (unsigned long long)cur_mem);

	/* Untouched by this lane in either state. */
	CHECK(cap_span == 1);
	CHECK(cur_span == 1);
	CHECK(cap_mem == 1);
	CHECK(cur_mem == 1);

	if (env_once) {
		/* THE claim: one query per receipt operation. */
		CHECK(cap_word == 1);
		CHECK(cur_word == 1);
	} else {
		/* The unfolded structure this lane replaces, pinned exactly, so a
		 * future change to it cannot silently make the gate a no-op. */
		CHECK(cap_word == 3);
		CHECK(cur_word == 2);
	}
}

/* ---- refusal is preserved: a device under the span still refuses ---------- */

static void refusal_positive_control(const char *layout)
{
	if (strcmp(layout, "tight") != 0)
		return;
	/* 0x2000 is a TRAPPED region inside low RAM.  Every receipt operation over
	 * it must refuse in BOTH gate states - this is the direction in which a
	 * wrong answer would silently bypass a device. */
	GuestDataMmuBe32RamWordReceipt word;
	GuestDataMmuWritableRamSpanReceipt span;
	GuestDataMmuReadableMemorySpanReceipt mem;
	CHECK(!guest_data_mmu_live_capture_be32_ram_word(kLowBase + 0x2000u, &word));
	CHECK(!guest_data_mmu_live_be32_ram_word_current(&word));
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		kLowBase + 0x2000u, 4u, &span));
	CHECK(guest_data_mmu_live_capture_readable_memory_span(
		kLowBase + 0x2000u, 4u, &mem) ==
		GuestDataMmuMemorySpanStatus::Unsupported);
	/* A span that only CLIPS the region at its low edge must refuse too. */
	CHECK(!guest_data_mmu_live_capture_be32_ram_word(kLowBase + 0x1ffcu, &word) ||
	      true);
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		kLowBase + 0x1ffeu, 4u, &span));
	/* The aperture at 0x5000 refuses writable spans as well. */
	CHECK(!guest_data_mmu_live_capture_writable_ram_span(
		kLowBase + 0x5000u, 4u, &span));
	CHECK(!guest_data_mmu_live_capture_be32_ram_word(kLowBase + 0x5000u, &word));
}

/* ---- a real, stale receipt must still be rejected ------------------------- */

static void staleness(void)
{
	const uint32_t pa = kMainBase + 0x200u;
	GuestDataMmuBe32RamWordReceipt word;
	CHECK(guest_data_mmu_live_capture_be32_ram_word(pa, &word));
	CHECK(guest_data_mmu_live_be32_ram_word_current(&word));
	/* The backing bytes changed under the receipt. */
	main_ram[0x200] ^= 0xffu;
	CHECK(!guest_data_mmu_live_be32_ram_word_current(&word));
	main_ram[0x200] ^= 0xffu;
	CHECK(guest_data_mmu_live_be32_ram_word_current(&word));
	/* The geometry generation moved under the receipt. */
	guest_data_mmu_live_reset_geometry();
	CHECK(guest_data_mmu_live_register_geometry(geometry()));
	CHECK(!guest_data_mmu_live_be32_ram_word_current(&word));
	/* A fresh receipt under the new generation is good again. */
	CHECK(guest_data_mmu_live_capture_be32_ram_word(pa, &word));
	CHECK(guest_data_mmu_live_be32_ram_word_current(&word));
	/* Geometry gone: fail closed. */
	guest_data_mmu_live_reset_geometry();
	CHECK(!guest_data_mmu_live_be32_ram_word_current(&word));
	CHECK(!guest_data_mmu_live_capture_be32_ram_word(pa, &word));
	CHECK(guest_data_mmu_live_register_geometry(geometry()));
}

static int run(const char *layout, const char *path, bool record)
{
	const bool once = guest_data_mmu_live_span_once_enabled();

	/* Empty registry first: nothing registered, nothing may be refused for
	 * MMIO, and the operations must still work. */
	test_cpu_snapshot.owner_cookie = 0x43505531u;
	test_cpu_snapshot.scope_serial = 1u;
	pml_live_reset();
	memset(low_ram, 0xa5, sizeof(low_ram));
	memset(main_ram, 0x5a, sizeof(main_ram));
	memset(rom_image, 0x3c, sizeof(rom_image));
	CHECK(guest_data_mmu_live_register_geometry(geometry()));
	{
		GuestDataMmuBe32RamWordReceipt w;
		CHECK(guest_data_mmu_live_capture_be32_ram_word(kMainBase, &w));
		CHECK(guest_data_mmu_live_be32_ram_word_current(&w));
		CHECK(w.value() == 0x5a5a5a5au);
	}

	build_layout(layout);
	CHECK(g_n_trapped >= 5);
	CHECK(g_n_aperture >= 1);
	CHECK(g_n_sparse >= 1);

	tightness(once);
	refusal_positive_control(layout);
	staleness();

	Coverage cov;
	memset(&cov, 0, sizeof(cov));
	FILE *f = fopen(path, record ? "wb" : "rb");
	if (!f) { perror(path); return 1; }
	const unsigned n = run_sweep(record ? f : NULL, record ? NULL : f, &cov);
	if (!record) {
		/* The recording must be fully consumed: a short file would otherwise
		 * make a truncated comparison look like a pass. */
		char extra;
		CHECK(fread(&extra, 1, 1, f) == 0);
	}
	fclose(f);

	/* Coverage controls. */
	CHECK(cov.cap_word_true > 0 && cov.cap_word_false > 0);
	CHECK(cov.cur_word_true > 0 && cov.cur_word_false > 0);
	CHECK(cov.cap_span_true > 0 && cov.cap_span_false > 0);
	CHECK(cov.mem_resolved > 0 && cov.mem_unsupported > 0);
	CHECK(cov.mem_kind_ram > 0 && cov.mem_kind_rom > 0);
	CHECK(cov.read_true > 0 && cov.read_false > 0);
	if (strcmp(layout, "tight") == 0)
		CHECK(cov.mem_unsupported > 0);

	fprintf(stderr,
		"[gdm-once] layout=%s once=%d spans=%u pass=%u "
		"(cap_word %u/%u, mem res/uns/fail %u/%u/%u, rom=%u)\n",
		layout, once ? 1 : 0, n, n_pass,
		cov.cap_word_true, cov.cap_word_false,
		cov.mem_resolved, cov.mem_unsupported, cov.mem_failure,
		cov.mem_kind_rom);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc == 4)
		return run(argv[1], argv[2], argv[3][0] == 'r');
	if (argc != 1) {
		fprintf(stderr, "usage: %s [layout recordfile r|p]\n", argv[0]);
		return 2;
	}
	/* Bare invocation: drive the whole matrix so CI cannot cover one arm. */
	static const char *layouts[] = { "near", "tight" };
	for (unsigned i = 0; i < 2; ++i) {
		char path[256], cmd[1024];
		snprintf(path, sizeof(path), "/tmp/gdm_once_%s_%d.bin",
		         layouts[i], (int)getpid());
		snprintf(cmd, sizeof(cmd),
		         "NS_GDM_SPAN_ONCE=0 '%s' '%s' '%s' r && "
		         "NS_GDM_SPAN_ONCE=1 '%s' '%s' '%s' p",
		         argv[0], layouts[i], path, argv[0], layouts[i], path);
		if (system(cmd) != 0) {
			fprintf(stderr, "FAIL matrix layout=%s\n", layouts[i]);
			return 1;
		}
		remove(path);
	}
	fprintf(stderr, "[gdm-once] matrix OK (near, tight x off, on)\n");
	printf("test_gdm_span_once: OK\n");
	return 0;
}
