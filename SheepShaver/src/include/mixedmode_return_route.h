#ifndef NS_MIXEDMODE_RETURN_ROUTE_H
#define NS_MIXEDMODE_RETURN_ROUTE_H

#include <stddef.h>
#include <stdint.h>

namespace newsheep {

enum MixedModeReturnRealm {
	MIXEDMODE_RETURN_REALM_UNKNOWN = 0,
	MIXEDMODE_RETURN_REALM_PHYSICAL,
	MIXEDMODE_RETURN_REALM_LOGICAL
};

struct MixedModeReturnStoreTuple { uint32_t site, opcode, ea, width, value; };
struct MixedModeReturnLoadTuple { uint32_t site, opcode, ea, width; };
struct MixedModeReturnClaim {
	MixedModeReturnStoreTuple producer;
	MixedModeReturnLoadTuple consumer;
	MixedModeReturnRealm realm;
	uint64_t generation, context;
};
struct MixedModeReturnStoreCompletion {
	MixedModeReturnStoreTuple transaction;
	MixedModeReturnRealm realm;
	uint64_t generation, context;
	bool producer_authenticated;
};
struct MixedModeReturnLoadRequest {
	MixedModeReturnLoadTuple transaction;
	uint64_t generation, context;
};
struct MixedModeReturnSelection {
	bool matched;
	MixedModeReturnRealm realm;
	uint64_t token, generation, context;
};

/* Validate the immutable 68k long-BSR word immediately before a continuation.
 * Kept pure so truncated and wraparound ROM coordinates are testable. */
bool MixedModeReturnIsLongBsrContinuation(const uint8_t *rom, size_t rom_size,
	uint32_t rom_base, uint32_t continuation);
/* Returns false and revokes a bounded producer grammar when dispatch retires
 * anywhere other than its exact next instruction. */
bool MixedModeReturnAdmitExpectedPc(uint32_t *expected_pc, uint32_t actual_pc);

enum MixedModeReturnStatus {
	MIXEDMODE_RETURN_OK = 0, MIXEDMODE_RETURN_NO_MATCH,
	MIXEDMODE_RETURN_REJECTED, MIXEDMODE_RETURN_STALE,
	MIXEDMODE_RETURN_ORDER, MIXEDMODE_RETURN_OVERFLOW
};

/* Bounded transaction lineage. It chooses backing only; the architectural
 * load still supplies and validates the organic value before consumption. */
class MixedModeReturnRoute {
public:
	static const size_t kCapacity = 8;
	MixedModeReturnRoute();
	MixedModeReturnStatus arm(const MixedModeReturnClaim &claim);
	MixedModeReturnStatus seal(const MixedModeReturnStoreCompletion &completion);
	MixedModeReturnStatus select(const MixedModeReturnLoadRequest &request,
	                            MixedModeReturnSelection *selection);
	MixedModeReturnStatus consume(const MixedModeReturnLoadRequest &request,
	                             uint64_t token, MixedModeReturnRealm actual_realm,
	                             uint32_t loaded_value);
	void completed_store(uint32_t ea, uint32_t width,
	                     MixedModeReturnRealm backing_realm);
	void reset();
	size_t depth() const { return depth_; }
private:
	struct Entry { MixedModeReturnClaim claim; uint64_t token; bool sealed; };
	Entry entries_[kCapacity];
	size_t depth_;
	uint64_t next_token_;
	void invalidate_from(size_t index);
};

MixedModeReturnRoute &AlineContinuationRouteGlobal();
MixedModeReturnRoute &JsrContinuationRouteGlobal();
MixedModeReturnRoute &LongBsrContinuationRouteGlobal();

} // namespace newsheep
#endif
