#include "mixedmode_return_route.h"
#include <string.h>

namespace newsheep {
bool MixedModeReturnIsLongBsrContinuation(const uint8_t *rom, size_t rom_size,
	uint32_t rom_base, uint32_t continuation)
{
	if (!rom || continuation < rom_base || continuation - rom_base < 6u)
		return false;
	const uint32_t offset = continuation - rom_base - 6u;
	return offset < rom_size && rom_size - offset >= 2u &&
	       rom[offset] == 0x61u && rom[offset + 1u] == 0xffu;
}

bool MixedModeReturnAdmitExpectedPc(uint32_t *expected_pc, uint32_t actual_pc)
{
	if (!expected_pc || !*expected_pc) return true;
	if (*expected_pc == actual_pc) return true;
	*expected_pc = 0;
	return false;
}

static bool valid_realm(MixedModeReturnRealm r)
{ return r == MIXEDMODE_RETURN_REALM_PHYSICAL || r == MIXEDMODE_RETURN_REALM_LOGICAL; }
static bool same_store(const MixedModeReturnStoreTuple &a,
	const MixedModeReturnStoreTuple &b)
{ return a.site==b.site && a.opcode==b.opcode && a.ea==b.ea &&
	       a.width==b.width && a.value==b.value; }
static bool same_load(const MixedModeReturnLoadTuple &a,
	const MixedModeReturnLoadTuple &b)
{ return a.site==b.site && a.opcode==b.opcode && a.ea==b.ea && a.width==b.width; }
static bool overlaps(uint32_t a, uint32_t aw, uint32_t b, uint32_t bw)
{
	if (!aw || !bw) return false;
	const uint64_t ae=(uint64_t)a+aw, be=(uint64_t)b+bw;
	return ae <= UINT64_C(0x100000000) && be <= UINT64_C(0x100000000) &&
	       (uint64_t)a < be && (uint64_t)b < ae;
}
MixedModeReturnRoute::MixedModeReturnRoute() : depth_(0), next_token_(1)
{ memset(entries_, 0, sizeof(entries_)); }
void MixedModeReturnRoute::invalidate_from(size_t i)
{ if (i<depth_) { memset(entries_+i,0,(depth_-i)*sizeof(entries_[0])); depth_=i; } }
MixedModeReturnStatus MixedModeReturnRoute::arm(const MixedModeReturnClaim &c)
{
	if (!c.producer.width || !c.consumer.width || !c.generation || !c.context ||
	    !valid_realm(c.realm)) return MIXEDMODE_RETURN_REJECTED;
	if (depth_ == kCapacity || !next_token_) return MIXEDMODE_RETURN_OVERFLOW;
	Entry &e=entries_[depth_++]; e.claim=c; e.token=next_token_++; e.sealed=false;
	return MIXEDMODE_RETURN_OK;
}
MixedModeReturnStatus MixedModeReturnRoute::seal(
	const MixedModeReturnStoreCompletion &c)
{
	if (!depth_) return MIXEDMODE_RETURN_NO_MATCH;
	Entry &e=entries_[depth_-1];
	if (e.sealed) { invalidate_from(depth_-1); return MIXEDMODE_RETURN_ORDER; }
	if (c.generation!=e.claim.generation || c.context!=e.claim.context) {
		invalidate_from(depth_-1); return MIXEDMODE_RETURN_STALE;
	}
	if (!c.producer_authenticated || c.realm!=e.claim.realm ||
	    !same_store(c.transaction,e.claim.producer)) {
		invalidate_from(depth_-1); return MIXEDMODE_RETURN_REJECTED;
	}
	e.sealed=true; return MIXEDMODE_RETURN_OK;
}
MixedModeReturnStatus MixedModeReturnRoute::select(
	const MixedModeReturnLoadRequest &r, MixedModeReturnSelection *s)
{
	if (s) memset(s,0,sizeof(*s));
	if (!depth_) return MIXEDMODE_RETURN_NO_MATCH;
	Entry &e=entries_[depth_-1];
	if (r.transaction.site!=e.claim.consumer.site ||
	    r.transaction.opcode!=e.claim.consumer.opcode) return MIXEDMODE_RETURN_NO_MATCH;
	if (r.generation!=e.claim.generation || r.context!=e.claim.context) {
		invalidate_from(depth_-1); return MIXEDMODE_RETURN_STALE;
	}
	if (!e.sealed || !same_load(r.transaction,e.claim.consumer)) {
		invalidate_from(depth_-1); return MIXEDMODE_RETURN_REJECTED;
	}
	if (s) { s->matched=true; s->realm=e.claim.realm; s->token=e.token;
		s->generation=e.claim.generation; s->context=e.claim.context; }
	return MIXEDMODE_RETURN_OK;
}
MixedModeReturnStatus MixedModeReturnRoute::consume(
	const MixedModeReturnLoadRequest &r, uint64_t token,
	MixedModeReturnRealm realm, uint32_t value)
{
	if (!depth_) return MIXEDMODE_RETURN_NO_MATCH;
	Entry &e=entries_[depth_-1];
	if (token!=e.token) { invalidate_from(depth_-1); return MIXEDMODE_RETURN_ORDER; }
	if (!e.sealed || r.generation!=e.claim.generation ||
	    r.context!=e.claim.context || !same_load(r.transaction,e.claim.consumer) ||
	    realm!=e.claim.realm || value!=e.claim.producer.value) {
		invalidate_from(depth_-1); return MIXEDMODE_RETURN_REJECTED;
	}
	memset(&e,0,sizeof(e)); --depth_; return MIXEDMODE_RETURN_OK;
}
void MixedModeReturnRoute::completed_store(uint32_t ea, uint32_t width,
	MixedModeReturnRealm realm)
{
	for (size_t i=0;i<depth_;++i) {
		const Entry &e=entries_[i];
		if (realm!=MIXEDMODE_RETURN_REALM_UNKNOWN &&
		    realm!=e.claim.realm) continue;
		if (overlaps(ea,width,e.claim.producer.ea,e.claim.producer.width)) {
			invalidate_from(i); return;
		}
	}
}
void MixedModeReturnRoute::reset()
{ memset(entries_,0,sizeof(entries_)); depth_=0; }
MixedModeReturnRoute &AlineContinuationRouteGlobal()
{ static MixedModeReturnRoute r; return r; }
MixedModeReturnRoute &JsrContinuationRouteGlobal()
{ static MixedModeReturnRoute r; return r; }
MixedModeReturnRoute &LongBsrContinuationRouteGlobal()
{ static MixedModeReturnRoute r; return r; }
} // namespace newsheep
