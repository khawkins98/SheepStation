/*
 * test_guest_vec_route - the pure half of the foreign-realm physical vector route
 * (guest_vec_route.h): realm classification, the NS_EXC_GUEST_VECTORS spelling, and the
 * stub-shape / table-slot check against a synthetic physical memory.
 *
 * The live lanes (DEC, EXT, program, FP/AltiVec unavailable, ISI, DSI, sc and the escape)
 * are exercised through the real binary by
 * jit-test/run-guest-vectors.sh. Stub words come from ppc_encode.h; field-level checks use
 * its independent extractors, never ROM bytes.
 */
#include "guest_vec_route.h"

#include <map>

static int failures = 0;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

namespace {

using namespace ns_guest_vec;

/* A sparse physical memory: absent words are unreadable. */
struct Mem {
	std::map<uint32_t, uint32_t> w;
	void put(uint32_t pa, uint32_t v) { w[pa] = v; }
	void erase(uint32_t pa) { w.erase(pa); }
};
bool rd(uint32_t pa, uint32_t *out, void *ctx)
{
	Mem *m = static_cast<Mem *>(ctx);
	auto it = m->w.find(pa);
	if ((pa & 3u) || it == m->w.end())
		return false;
	*out = it->second;
	return true;
}

const uint32_t kTable = 0x00bdcd50u;   /* the measured VPC SPRG3 (vpc14 B4) */

/* The measured low page (vpc15 M-A), planted from mnemonics. */
void plant(Mem &m)
{
	const uint32_t full[] = { kDsi, kIsi, kExt, kAlign, kProgram, kFpUnavail, kDec, kSc };
	for (uint32_t v : full)
		for (unsigned i = 0; i < kFullWords; ++i)
			m.put(v + 4u * i, i == 1 ? ppc_encode::b(0x2c) : full_word(v, i));
	for (uint32_t v : { (uint32_t)kPerfMon, (uint32_t)kVecUnavail })
		for (unsigned i = 0; i < kDispatchWords; ++i)
			m.put(v + 4u * i, dispatch_word(v, i));
	for (unsigned i = 0; i < kDispatcherWords; ++i)
		m.put(kDispatcher + 4u * i, dispatcher_word(i));
	m.put(kTable, 0);   /* the dispatcher's r2 park */
	for (uint32_t off = 0x0c; off <= 0x3c; off += 4)
		m.put(kTable + off, 0x12f6fc00u + off * 0x10u);
}

void test_classify()
{
	const uint32_t K = 0x0fdfe000u, kernel_sdr1 = 0x0fe0001fu;
	/* B4: VPC's SDR1 00be0000 and SPRG0 00bdc000 -> Foreign. */
	CHECK(classify_values(true, K, 0x00be0000u, 0x00bdc000u) == Realm::Foreign);
	/* The window between VPC's mtsdr1 and its SPRG0 load: SPRG0 still the kernel's. */
	CHECK(classify_values(true, K, 0x00be0000u, K) == Realm::Kernel);
	/* Kernel SDR1 with a stray SPRG0: not positively foreign -> today's behaviour. */
	CHECK(classify_values(true, K, kernel_sdr1, 0x00bdc000u) == Realm::Kernel);
	/* Stock: both on the identity. */
	CHECK(classify_values(true, K, kernel_sdr1, K) == Realm::Kernel);
	/* An Init.s-order relocation (SPRG0 == the new SDR1's derived KDP) is the kernel's. */
	CHECK(classify_values(true, K, 0x07e0001fu, 0x07dfe000u) == Realm::Kernel);
	/* No identity, or the NS_NK_KDP_FROM_SDR1 escape: always Kernel. */
	CHECK(classify_values(true, 0, 0x00be0000u, 0x00bdc000u) == Realm::Kernel);
	CHECK(classify_values(false, K, 0x00be0000u, 0x00bdc000u) == Realm::Kernel);
}

void test_gate()
{
	CHECK(gate_parse(NULL) == 1);
	CHECK(gate_parse("") == 1);
	CHECK(gate_parse("1") == 1);
	CHECK(gate_parse("0") == 0);
	CHECK(gate_parse("off") == -1);
	CHECK(gate_parse("01") == -1);
}

void test_words()
{
	/* Independent field readings of the expected shapes. */
	CHECK(ppc_encode::x_primary(full_word(kIsi, 6)) == 32 && ppc_encode::x_d(full_word(kIsi, 6)) == 0x10);
	CHECK(ppc_encode::x_d(full_word(kDsi, 6)) == 0x0c && ppc_encode::x_d(full_word(kSc, 6)) == 0x30);
	CHECK(ppc_encode::x_d(full_word(kDec, 6)) == 0x24 && ppc_encode::x_d(full_word(kFpUnavail, 6)) == 0x20);
	CHECK(full_word(kIsi, 8) == (ppc_encode::blr() | 1u));
	CHECK(ppc_encode::x_spr(full_word(kIsi, 5)) == 275 && ppc_encode::x_xo10(full_word(kIsi, 5)) == 339);
	CHECK(ppc_encode::x_primary(dispatch_word(kVecUnavail, 1)) == 14 &&
	      ppc_encode::x_d(dispatch_word(kVecUnavail, 1)) == 0xf20 &&
	      ppc_encode::x_ra(dispatch_word(kVecUnavail, 1)) == 0);
	/* b 0x180 from 0xf28: displacement -0xda8. */
	CHECK(dispatch_word(kVecUnavail, 2) == ppc_encode::b(-0xda8));
	CHECK(slot_offset(kVecUnavail) == 0x3c && slot_offset(kPerfMon) == 0x3c && slot_offset(kIsi) == 0x10);
}

void test_check_ok()
{
	Mem m;
	plant(m);
	const uint32_t msr = 0x00009933u;   /* VPC's interrupted MSR: LE=1, ILE=0, IP=0 */
	for (uint32_t v : { (uint32_t)kDsi, (uint32_t)kIsi, (uint32_t)kExt, (uint32_t)kProgram,
	                    (uint32_t)kFpUnavail, (uint32_t)kDec, (uint32_t)kSc }) {
		const Check c = check(v, msr, kTable, rd, &m);
		CHECK(c.refusal == Refusal::None && c.shape == Shape::Full && c.vector_pa == v);
		CHECK(c.slot_pa == kTable + slot_offset(v) && c.handler == 0x12f6fc00u + slot_offset(v) * 0x10u);
	}
	for (uint32_t v : { (uint32_t)kPerfMon, (uint32_t)kVecUnavail }) {
		const Check c = check(v, msr, kTable, rd, &m);
		CHECK(c.refusal == Refusal::None && c.shape == Shape::Dispatch && c.vector_pa == v);
	}
}

void test_check_refusals()
{
	Mem m;
	plant(m);
	/* IP=1 (firmware vectors) and ILE=1 (LE handlers) are refused. */
	CHECK(check(kIsi, 0x00009973u, kTable, rd, &m).refusal == Refusal::UnsupportedMsr);
	CHECK(check(kIsi, 0x00019932u, kTable, rd, &m).refusal == Refusal::UnsupportedMsr);
	/* No measured shape: trace. Alignment (0x600) has the full stub (vpc15 M-A). */
	CHECK(check(kAlign, 0x9932u, kTable, rd, &m).refusal == Refusal::None);
	CHECK(check(kTrace, 0x9932u, kTable, rd, &m).refusal == Refusal::NoShape);
	/* Every full-stub word is load-bearing, word 1 only needs to be a plain b. */
	for (unsigned i = 0; i < kFullWords; ++i) {
		Mem mm = m;
		const uint32_t orig = mm.w[kDec + 4u * i];
		mm.put(kDec + 4u * i, i == 1 ? ppc_encode::b(0x2c) | 1u : orig ^ 0x00010000u);
		const Check c = check(kDec, 0x9932u, kTable, rd, &mm);
		CHECK(c.refusal == Refusal::StubMismatch && c.bad_pa == kDec + 4u * i);
	}
	{
		Mem mm = m;   /* any plain b is admitted as word 1 */
		mm.put(kDec + 4u, ppc_encode::b(0x100));
		CHECK(check(kDec, 0x9932u, kTable, rd, &mm).refusal == Refusal::None);
	}
	{
		Mem mm = m;   /* the 0x400 stub loading the 0x300 slot is not the 0x400 shape */
		mm.put(kIsi + 24u, full_word(kDsi, 6));
		const Check c = check(kIsi, 0x9932u, kTable, rd, &mm);
		CHECK(c.refusal == Refusal::StubMismatch && c.bad_value == full_word(kDsi, 6) &&
		      c.want_value == full_word(kIsi, 6));
	}
	{
		Mem mm = m;   /* an unreadable stub word */
		mm.erase(kExt + 8u);
		CHECK(check(kExt, 0x9932u, kTable, rd, &mm).refusal == Refusal::StubUnreadable);
	}
	{
		Mem mm = m;   /* the short stub needs the dispatcher prefix too */
		mm.put(kDispatcher + 8u, ppc_encode::stw(3, 0, 1));
		const Check c = check(kVecUnavail, 0x9932u, kTable, rd, &mm);
		CHECK(c.refusal == Refusal::StubMismatch && c.bad_pa == kDispatcher + 8u);
		mm = m;
		mm.erase(kDispatcher + 12u);
		CHECK(check(kVecUnavail, 0x9932u, kTable, rd, &mm).refusal == Refusal::StubUnreadable);
		mm = m;   /* li r1,0xf00 at 0xF20 is the F00 shape, not F20's */
		mm.put(kVecUnavail + 4u, dispatch_word(kPerfMon, 1));
		CHECK(check(kVecUnavail, 0x9932u, kTable, rd, &mm).refusal == Refusal::StubMismatch);
		mm = m;   /* the dispatcher parks r2 at [SPRG3+0] */
		mm.erase(kTable);
		CHECK(check(kVecUnavail, 0x9932u, kTable, rd, &mm).refusal == Refusal::SlotInvalid);
		CHECK(check(kIsi, 0x9932u, kTable, rd, &mm).refusal == Refusal::None);
	}
	/* Table and slot. */
	CHECK(check(kIsi, 0x9932u, 0u, rd, &m).refusal == Refusal::NoTable);
	CHECK(check(kIsi, 0x9932u, 0xdeadbeefu, rd, &m).refusal == Refusal::NoTable);
	CHECK(check(kIsi, 0x9932u, 0xfffffff8u, rd, &m).refusal == Refusal::NoTable);
	for (uint32_t bad : { 0u, 0xdeadbeefu, 0xffffffffu, 0x12f6fc62u }) {
		Mem mm = m;
		mm.put(kTable + 0x10u, bad);
		const Check c = check(kIsi, 0x9932u, kTable, rd, &mm);
		CHECK(c.refusal == Refusal::SlotInvalid && c.bad_pa == kTable + 0x10u);
	}
	{
		Mem mm = m;
		mm.erase(kTable + 0x24u);
		CHECK(check(kDec, 0x9932u, kTable, rd, &mm).refusal == Refusal::SlotInvalid);
	}
	CHECK(check(kIsi, 0x9932u, kTable, NULL, NULL).refusal == Refusal::StubUnreadable);
}

}  // namespace

int main()
{
	test_classify();
	test_gate();
	test_words();
	test_check_ok();
	test_check_refusals();
	if (failures) {
		fprintf(stderr, "test_guest_vec_route: %d FAILED\n", failures);
		return 1;
	}
	printf("test_guest_vec_route: all passed\n");
	return 0;
}
