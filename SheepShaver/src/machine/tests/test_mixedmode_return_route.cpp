#include "mixedmode_return_route.h"
#include <assert.h>
#include <stdio.h>
using namespace newsheep;
static unsigned checks;
#define CHECK(x) do { assert(x); ++checks; } while (0)
static MixedModeReturnClaim claim(uint32_t ea, uint32_t value, uint64_t id)
{
	MixedModeReturnClaim c={{0x10,0x11,ea,4,value},{0x20,0x21,ea,4},
		MIXEDMODE_RETURN_REALM_LOGICAL,id,id}; return c;
}
static MixedModeReturnStoreCompletion completion(const MixedModeReturnClaim &c)
{
	MixedModeReturnStoreCompletion s={c.producer,c.realm,c.generation,c.context,true};
	return s;
}
static MixedModeReturnLoadRequest request(const MixedModeReturnClaim &c)
{ MixedModeReturnLoadRequest r={c.consumer,c.generation,c.context}; return r; }
int main()
{
	const uint8_t rom[] = {0x61,0xff,0,0,0,0,0,0};
	CHECK(MixedModeReturnIsLongBsrContinuation(rom,sizeof(rom),0x50000000u,
		0x50000006u));
	CHECK(!MixedModeReturnIsLongBsrContinuation(rom,1u,0x50000000u,
		0x50000006u));
	CHECK(!MixedModeReturnIsLongBsrContinuation(rom,sizeof(rom),0x50000000u,
		0x50000005u));
	CHECK(!MixedModeReturnIsLongBsrContinuation(rom,sizeof(rom),0x50000000u,
		0xffffffffu));
	CHECK(!MixedModeReturnIsLongBsrContinuation(NULL,sizeof(rom),0x50000000u,
		0x50000006u));
	uint32_t expected=0x68067e28u;
	CHECK(MixedModeReturnAdmitExpectedPc(&expected,0x68067e28u));
	CHECK(expected==0x68067e28u);
	expected=0x68067e28u;
	CHECK(!MixedModeReturnAdmitExpectedPc(&expected,0x00f10000u));
	CHECK(expected==0u);
	/* Returning to the high-population shared tail cannot revive the revoked
	 * producer grammar; a new upstream grammar must set an expectation again. */
	CHECK(MixedModeReturnAdmitExpectedPc(&expected,0x68067e28u));
	CHECK(expected==0u);
	expected=0x680616d0u;
	CHECK(!MixedModeReturnAdmitExpectedPc(&expected,0x00f00500u));
	CHECK(expected==0u);
	MixedModeReturnRoute r;
	MixedModeReturnClaim outer=claim(0x1000,0x2000,1), inner=claim(0xff0,0x3000,2);
	CHECK(r.arm(outer)==MIXEDMODE_RETURN_OK); CHECK(r.seal(completion(outer))==MIXEDMODE_RETURN_OK);
	CHECK(r.arm(inner)==MIXEDMODE_RETURN_OK); CHECK(r.seal(completion(inner))==MIXEDMODE_RETURN_OK);
	MixedModeReturnSelection s={};
	CHECK(r.select(request(inner),&s)==MIXEDMODE_RETURN_OK && s.realm==MIXEDMODE_RETURN_REALM_LOGICAL);
	CHECK(r.consume(request(inner),s.token,s.realm,inner.producer.value)==MIXEDMODE_RETURN_OK);
	CHECK(r.select(request(outer),&s)==MIXEDMODE_RETURN_OK);
	CHECK(r.consume(request(outer),s.token,s.realm,outer.producer.value)==MIXEDMODE_RETURN_OK);
	CHECK(r.depth()==0);
	CHECK(r.arm(outer)==MIXEDMODE_RETURN_OK); CHECK(r.seal(completion(outer))==MIXEDMODE_RETURN_OK);
	r.completed_store(outer.producer.ea,1,MIXEDMODE_RETURN_REALM_PHYSICAL);
	CHECK(r.depth()==1); /* same number, proven-disjoint backing */
	r.completed_store(outer.producer.ea+3,1,MIXEDMODE_RETURN_REALM_UNKNOWN);
	CHECK(r.depth()==0); /* unknown aliases fail closed */
	for (size_t i=0;i<MixedModeReturnRoute::kCapacity;++i) {
		MixedModeReturnClaim c=claim(0x2000-(uint32_t)i*4,0x3000+(uint32_t)i*4,i+10);
		CHECK(r.arm(c)==MIXEDMODE_RETURN_OK); CHECK(r.seal(completion(c))==MIXEDMODE_RETURN_OK);
	}
	CHECK(r.arm(claim(0x100,0x200,99))==MIXEDMODE_RETURN_OVERFLOW);
	r.reset(); CHECK(r.depth()==0);
	puts("test_mixedmode_return_route: PASS"); return 0;
}
