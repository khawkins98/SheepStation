#include <stdio.h>
#include <stdlib.h>
#include "ns_bootstack_resource_contract.h"
#include "ns_bootstack_handle_slot_read.h"

static unsigned checks;
static void require(bool ok, const char *name)
{
	++checks;
	if (!ok) { fprintf(stderr, "FAIL %s\n", name); exit(1); }
}

struct ReadFixture {
	bool mmio, copy_ok;
	unsigned mmio_calls, resolve_calls, copy_calls;
	uintptr_t host;
	uint8_t bytes[4];
};
static bool test_mmio(void *opaque, uint32_t)
{
	ReadFixture *f = (ReadFixture *)opaque; ++f->mmio_calls; return f->mmio;
}
static uintptr_t test_resolve(void *opaque, uint32_t)
{
	ReadFixture *f = (ReadFixture *)opaque; ++f->resolve_calls; return f->host;
}
static bool test_copy(void *opaque, uintptr_t host, uint8_t *out, size_t size)
{
	ReadFixture *f = (ReadFixture *)opaque; ++f->copy_calls;
	if (!f->copy_ok || host != f->host || size != 4u) return false;
	for (unsigned i = 0; i < 4; ++i) out[i] = f->bytes[i];
	return true;
}

static NsBootStackResourceContract staged(NsBootStackMode mode,
	uint32_t resource_ea = 0x07e11b66u, uint32_t offset = 4u,
	uint32_t size = 6u, uint32_t handle_ea = 0x00123400u)
{
	NsBootStackResourceContract c;
	c.set_mode(mode);
	c.writer(0x626f6f74u, 3, 0x002aa3e2u, resource_ea, handle_ea,
	         offset, size, 0x51c9u, 0xfffau, 0x2e49u);
	return c;
}

static void sampled_fallback(NsBootStackMode mode, uint32_t pc, bool measured,
	uint32_t value, NsBootStackEaJoin ea_join,
	NsBootStackHandleSlotJoin slot_join, NsBootStackFailure failure)
{
	NsBootStackResourceContract c = staged(mode);
	require(c.observe(pc, 0xfe4cu, true), "candidate eligible for slot sample");
	require(c.receipt().first_failure == NS_BOOTSTACK_OK,
	        "EA difference does not suppress slot sample");
	c.handle_slot(measured, value, pc);
	require(c.receipt().ea_join == ea_join, "EA join retained");
	require(c.receipt().handle_slot_join == slot_join, "slot join retained");
	require(c.receipt().first_failure == failure, "terminal reason retained");
	NsBootStackMode selected = NS_BOOTSTACK_MOVEA;
	require(!c.enter(pc + 2u, 1u, 2u, &selected), "experimental enter refused");
	uint32_t a1 = 1u, a7 = 2u;
	NsBootStackApplyTreatment(selected, 0, 0x10000000u, &a1, &a7);
	require(a1 == 0x0c000000u && a7 == a1, "legacy fallback runs");
}

int main()
{
	require(NsBootStackParseMode(NULL) == NS_BOOTSTACK_DISABLED, "unset");
	require(NsBootStackParseMode("") == NS_BOOTSTACK_DISABLED, "empty");
	require(NsBootStackParseMode("x") == NS_BOOTSTACK_DISABLED, "malformed");
	require(NsBootStackParseMode("10") == NS_BOOTSTACK_DISABLED, "multichar");
	require(NsBootStackParseMode("0") == NS_BOOTSTACK_LEGACY, "literal zero");
	require(NsBootStackParseMode("1") == NS_BOOTSTACK_MOVEA, "literal one");
	{ ReadFixture f = {false, true, 0, 0, 0, 0x400012340000u, {0x07,0xe1,0x1b,0x66}};
	  uint32_t value = 0; require(NsBootStackReadHandleSlotBounded(0x00123400u, &value, &f,
	          test_mmio, test_resolve, test_copy), "bounded slot read");
	  require(value == 0x07e11b66u, "slot read guest endian");
	  require(f.mmio_calls == 1 && f.resolve_calls == 1 && f.copy_calls == 1, "slot read call shape"); }
	{ ReadFixture f = {true, true, 0, 0, 0, 0x400012340000u, {0,0,0,0}};
	  uint32_t value = 0; require(!NsBootStackReadHandleSlotBounded(0x00123400u, &value, &f,
	          test_mmio, test_resolve, test_copy), "MMIO refused");
	  require(f.mmio_calls == 1 && f.resolve_calls == 0 && f.copy_calls == 0, "MMIO has no side effect"); }
	{ ReadFixture f = {false, false, 0, 0, 0, 0x400012340000u, {0,0,0,0}};
	  uint32_t value = 0; require(!NsBootStackReadHandleSlotBounded(0x00123400u, &value, &f,
	          test_mmio, test_resolve, test_copy), "unreadable translated host refused");
	  require(f.resolve_calls == 1 && f.copy_calls == 1, "unreadable still uses selected host"); }
	{ ReadFixture f = {false, true, 0, 0, 0, UINTPTR_MAX - 2u, {0,0,0,0}};
	  uint32_t value = 0; require(!NsBootStackReadHandleSlotBounded(0x00123400u, &value, &f,
	          test_mmio, test_resolve, test_copy), "host span overflow refused");
	  require(f.resolve_calls == 1 && f.copy_calls == 0, "overflow has no copy side effect"); }
	{ ReadFixture f = {false, true, 0, 0, 0, 0x400012340000u, {0,0,0,0}};
	  uint32_t value = 0; require(!NsBootStackReadHandleSlotBounded(0x00123402u, &value, &f,
	          test_mmio, test_resolve, test_copy), "unaligned handle refused");
	  require(f.mmio_calls == 0 && f.resolve_calls == 0 && f.copy_calls == 0,
	          "unaligned handle has no read side effect"); }

	for (int mode = NS_BOOTSTACK_LEGACY; mode <= NS_BOOTSTACK_MOVEA; ++mode) {
		sampled_fallback((NsBootStackMode)mode, 0x07e11b6au, true,
		                 0x07e11b66u, NS_BOOTSTACK_EA_JOIN_SAME,
		                 NS_BOOTSTACK_HANDLE_SLOT_CONSUMER_BASE,
		                 NS_BOOTSTACK_BACKING_UNMEASURED);
		sampled_fallback((NsBootStackMode)mode, 0x07e11b68u, true,
		                 0x07e11b66u, NS_BOOTSTACK_EA_JOIN_DIFFERENT,
		                 NS_BOOTSTACK_HANDLE_SLOT_WRITER_BASE,
		                 NS_BOOTSTACK_BACKING_UNMEASURED);
		sampled_fallback((NsBootStackMode)mode, 0x07e11b68u, true,
		                 0x22222222u, NS_BOOTSTACK_EA_JOIN_DIFFERENT,
		                 NS_BOOTSTACK_HANDLE_SLOT_ELSEWHERE,
		                 NS_BOOTSTACK_BACKING_UNMEASURED);
		sampled_fallback((NsBootStackMode)mode, 0x07e11b68u, false,
		                 0u, NS_BOOTSTACK_EA_JOIN_DIFFERENT,
		                 NS_BOOTSTACK_HANDLE_SLOT_UNMEASURED,
		                 NS_BOOTSTACK_HANDLE_SLOT_READ_UNMEASURED);
	}

	{ auto c = staged(NS_BOOTSTACK_MOVEA, 0xfffffffdu, 4u, 16u);
	  require(!c.observe(1u, 0xfe4cu, true), "writer arithmetic overflow refused");
	  require(c.receipt().first_failure == NS_BOOTSTACK_EA_UNMEASURED, "overflow reason"); }
	{ auto c = staged(NS_BOOTSTACK_MOVEA, 0x00000ffcu, 4u, 6u);
	  require(c.observe(0x1000u, 0xfe4cu, true), "cross-page candidate eligible");
	  c.handle_slot(true, 0x00000ffcu, 0x1000u);
	  require(c.receipt().handle_slot_join == NS_BOOTSTACK_HANDLE_SLOT_CONSUMER_BASE,
	          "cross-page consumer base"); }
	{ auto c = staged(NS_BOOTSTACK_MOVEA); require(c.handle_ea() == 0x00123400u, "handle retained"); }
	{ NsBootStackResourceContract c; c.set_mode(NS_BOOTSTACK_MOVEA);
	  c.writer(0x626f6f74u, 3, 1u, 0x1000u, 0x2000u, 4u, 5u, 0x51c9u, 0xfffau, 0x2e49u);
	  require(!c.observe(0x1004u, 0xfe4cu, true), "short header missing");
	  require(c.receipt().first_failure == NS_BOOTSTACK_WRITER_MISSING, "short header reason"); }
	{ NsBootStackResourceContract c; c.set_mode(NS_BOOTSTACK_MOVEA);
	  c.writer(0x626f6f74u, 3, 1u, 0x1000u, 0x2000u, 3u, 6u, 0x51c9u, 0xfffau, 0x2e49u);
	  require(!c.observe(0x1003u, 0xfe4cu, true), "missing prefix refused"); }
	{ auto c = staged(NS_BOOTSTACK_MOVEA);
	  c.writer(0x626f6f74u, 3, 2u, 0x2000u, 0x3000u, 4u, 16u, 0x51c9u, 0xfffau, 0x2e49u);
	  require(!c.observe(0x07e11b6au, 0xfe4cu, true), "duplicate writer");
	  require(c.receipt().first_failure == NS_BOOTSTACK_WRITER_AMBIGUOUS, "duplicate reason"); }
	{ auto c = staged(NS_BOOTSTACK_MOVEA); require(!c.observe(0x07e11b6au, 0xfe73u, true), "wrong opcode"); }
	{ auto c = staged(NS_BOOTSTACK_MOVEA); require(!c.observe(0x07e11b6au, 0xfe4cu, false), "prepublish"); }
	{ auto c = staged(NS_BOOTSTACK_MOVEA); require(c.observe(0x07e11b6au, 0xfe4cu, true), "first consumer");
	  require(!c.observe(0x07e11b6au, 0xfe4cu, true), "duplicate consumer"); }
	{ auto c = staged(NS_BOOTSTACK_MOVEA); require(c.observe(0x07e11b6au, 0xfe4cu, true), "missing-feed eligible");
	  NsBootStackMode selected = NS_BOOTSTACK_MOVEA;
	  require(!c.enter(0x002aa3e4u, 1u, 2u, &selected), "missing feed refuses enter");
	  require(c.receipt().first_failure == NS_BOOTSTACK_HANDLE_SLOT_READ_UNMEASURED,
	          "missing feed reason");
	  uint32_t a1 = 1u, a7 = 2u; NsBootStackApplyTreatment(selected, 0, 0x10000000u, &a1, &a7);
	  require(a1 == 0x0c000000u && a7 == a1, "missing feed keeps legacy fallback"); }
	{ auto c = staged(NS_BOOTSTACK_MOVEA); require(c.observe(0x07e11b6au, 0xfe4cu, true), "PC-bind eligible");
	  c.handle_slot(true, 0x07e11b66u, 0x07e11b68u);
	  require(c.receipt().first_failure == NS_BOOTSTACK_CONSUMER_IDENTITY,
	          "slot feed PC must match observed PC");
	  require(c.receipt().handle_slot_join == NS_BOOTSTACK_HANDLE_SLOT_UNMEASURED,
	          "mismatched PC cannot manufacture slot join"); }

	printf("PASS bootstack-resource-contract checks=%u\n", checks);
	return 0;
}
