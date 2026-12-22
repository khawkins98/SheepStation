#include "../../include/ns_chrp_execution_authority.h"
#include <stdio.h>

static unsigned checks, failures, guest_calls;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; fprintf(stderr, "FAIL line=%d %s\n", __LINE__, #x); } } while (0)
static void guest_call() { ++guest_calls; }
static NsChrpAuthorityRecord record(uint32_t ea)
{
	NsChrpAuthorityRecord r = {};
	r.ea = ea; r.owner = 7; r.scope = 9; r.generation = 11; r.authenticated = 1;
	return r;
}
static uint64_t stage_and_bind(NsChrpExecutionAuthority<4> &a, uint64_t shape = 3)
{
	NsChrpAuthorityRecord rows[2] = { record(0x0020f078), record(0x0020f0b4) };
	const uint64_t token = a.stage(rows, 2, rows[0].ea, 11, false);
	CHECK(token != 0);
	CHECK(a.bind(token, rows[0].ea, (void *)guest_call, shape, 11));
	return token;
}
static void identity_refusal(unsigned which)
{
	NsChrpExecutionAuthority<4> a;
	const uint64_t token = stage_and_bind(a, 9);
	uint32_t pc = 0x0020f078; const void *code = (void *)guest_call;
	uint64_t shape = 9, generation = 11, owner = 7, scope = 9;
	if (which == 0) pc += 4;
	if (which == 1) code = (void *)identity_refusal;
	if (which == 2) shape++;
	if (which == 3) generation++;
	if (which == 4) owner++;
	if (which == 5) scope++;
	CHECK(!a.enter(token, pc, code, shape, generation, owner, scope));
	guest_call();
	CHECK(a.incomplete());
}
int main()
{
	NsChrpAuthorityRecord rows[2] = { record(0x0020f078), record(0x0020f0b4) };
	{
		NsChrpExecutionAuthority<4> a;
		const uint64_t token = stage_and_bind(a);
		CHECK(a.enter(token, rows[0].ea, (void *)guest_call, 3, 11, 7, 9));
		unsigned index = 9;
		CHECK(a.instruction_enter(token, rows[1].ea, &index) && index == 1);
		guest_call(); CHECK(a.leave(token)); CHECK(!a.active());
	}
	/* A fresh code-cache process starts with shape epoch zero. It is an
	 * identity value, not a missing-pointer sentinel. */
	{
		NsChrpExecutionAuthority<4> a;
		const uint64_t token = stage_and_bind(a, 0);
		CHECK(a.enter(token, rows[0].ea, (void *)guest_call, 0, 11, 7, 9));
		CHECK(a.leave(token));
	}
	{
		NsChrpExecutionAuthority<4> a;
		const uint64_t token = a.stage(rows, 2, rows[0].ea, 11, true);
		CHECK(token && a.cache_revalidated());
		CHECK(a.bind(token, rows[0].ea, (void *)guest_call, 4, 11));
		CHECK(a.enter(token, rows[0].ea, (void *)guest_call, 4, 11, 7, 9));
		CHECK(a.leave(token));
	}
	for (unsigned i = 0; i < 6; ++i)
		identity_refusal(i);
	{
		NsChrpExecutionAuthority<4> a;
		const uint64_t token = stage_and_bind(a, 6);
		CHECK(a.enter(token, rows[0].ea, (void *)guest_call, 6, 11, 7, 9));
		CHECK(!a.enter(token, rows[0].ea, (void *)guest_call, 6, 11, 7, 9));
		CHECK(a.instruction_enter(token, rows[0].ea, 0));
		CHECK(!a.instruction_enter(token, rows[0].ea, 0));
		CHECK(!a.leave(token + 1) && a.active());
		CHECK(a.leave(token));
	}
	{
		NsChrpExecutionAuthority<4> a;
		const uint64_t old = stage_and_bind(a, 7);
		CHECK(a.enter(old, rows[0].ea, (void *)guest_call, 7, 11, 7, 9));
		a.abandon();
		const uint64_t fresh = a.stage(rows, 2, rows[0].ea, 11, false);
		CHECK(fresh && fresh != old);
		CHECK(!a.enter(old, rows[0].ea, (void *)guest_call, 7, 11, 7, 9));
		guest_call();
	}
	{
		NsChrpExecutionAuthority<4> a;
		NsChrpAuthorityRecord duplicate[2] = { record(0x20f078), record(0x20f078) };
		CHECK(!a.stage(duplicate, 2, duplicate[0].ea, 11, false));
		CHECK(a.first_failure() == NS_CHRP_AUTH_IDENTITY);
	}
	{
		NsChrpExecutionAuthority<4> a;
		NsChrpAuthorityRecord wrong = record(0x20f078); wrong.generation = 12;
		CHECK(!a.stage(&wrong, 1, wrong.ea, 11, false));
	}
	{
		NsChrpExecutionAuthority<4> a(UINT64_MAX);
		CHECK(!a.stage(rows, 2, rows[0].ea, 11, false));
		CHECK(!a.stage(rows, 2, rows[0].ea, 11, false));
		CHECK(a.first_failure() == NS_CHRP_AUTH_TOKEN_WRAP);
	}
	{
		NsChrpExecutionAuthority<4> a;
		NsChrpAuthorityRecord fault = record(0x20f078);
		fault.fault = 1; fault.authenticated = 0;
		const uint64_t token = a.stage(&fault, 1, fault.ea, 11, true);
		CHECK(a.bind(token, fault.ea, (void *)guest_call, 8, 11));
		CHECK(a.enter(token, fault.ea, (void *)guest_call, 8, 11, 7, 9));
		CHECK(!a.instruction_enter(token, fault.ea, 0));
		guest_call();
	}
	printf("CHRP-EXECUTION-AUTHORITY: %s checks=%u failures=%u guest_calls=%u\n",
	       failures ? "FAIL" : "PASS", checks, failures, guest_calls);
	return failures ? 1 : 0;
}
