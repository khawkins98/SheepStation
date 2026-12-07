#ifndef NS_CHRP_EXECUTION_AUTHORITY_H
#define NS_CHRP_EXECUTION_AUTHORITY_H

#include <stdint.h>
#include <string.h>

enum NsChrpAuthorityFailure : uint8_t {
	NS_CHRP_AUTH_OK = 0,
	NS_CHRP_AUTH_BUSY,
	NS_CHRP_AUTH_STALE,
	NS_CHRP_AUTH_IDENTITY,
	NS_CHRP_AUTH_UNMATCHED_PC,
	NS_CHRP_AUTH_DUPLICATE_PC,
	NS_CHRP_AUTH_WRONG_LEAVE,
	NS_CHRP_AUTH_TOKEN_WRAP
};

struct NsChrpAuthorityRecord {
	uint32_t ea;
	uint64_t owner, scope, generation;
	uint8_t authenticated, fault, reject, entered;
};

template <unsigned Capacity>
class NsChrpExecutionAuthority {
public:
	explicit NsChrpExecutionAuthority(uint64_t initial_token = 1)
	{
		memset(this, 0, sizeof(*this));
		next_token_ = initial_token;
		poisoned_ = initial_token == 0;
	}

	uint64_t stage(const NsChrpAuthorityRecord *records, unsigned count,
	               uint32_t entry_pc, uint64_t mapping_generation,
	               bool cache_revalidated)
	{
		if (poisoned_) {
			fail(NS_CHRP_AUTH_TOKEN_WRAP);
			return 0;
		}
		if (staged_ || bound_ || active_) {
			fail(NS_CHRP_AUTH_BUSY);
			return 0;
		}
		if (!records || count == 0 || count > Capacity || entry_pc == 0 ||
		    mapping_generation == 0 || !valid_records(records, count, mapping_generation)) {
			fail(NS_CHRP_AUTH_IDENTITY);
			return 0;
		}

		const uint64_t token = next_token_++;
		/* Never reopen the token namespace after wrap: an old generated owner
		 * must remain stale for the lifetime of this process. */
		if (token == 0 || next_token_ == 0) {
			poisoned_ = true;
			fail(NS_CHRP_AUTH_TOKEN_WRAP);
			return 0;
		}
		memcpy(records_, records, count * sizeof(*records));
		count_ = count;
		entry_pc_ = entry_pc;
		mapping_generation_ = mapping_generation;
		token_ = token;
		cache_revalidated_ = cache_revalidated;
		staged_ = true;
		return token;
	}

	bool bind(uint64_t token, uint32_t entry_pc, const void *code,
	          uint64_t shape, uint64_t mapping_generation)
	{
		if (!staged_ || token != token_) {
			fail(NS_CHRP_AUTH_STALE);
			return false;
		}
		/* `shape` is an opaque JIT epoch. Its initial value is legitimately zero;
		 * code pointer plus the sealed mapping generation establish identity. */
		if (entry_pc != entry_pc_ || !code ||
		    mapping_generation != mapping_generation_) {
			fail(NS_CHRP_AUTH_IDENTITY);
			staged_ = false;
			return false;
		}
		code_ = code;
		shape_ = shape;
		staged_ = false;
		bound_ = true;
		return true;
	}

	bool enter(uint64_t token, uint32_t entry_pc, const void *code,
	           uint64_t shape, uint64_t mapping_generation,
	           uint64_t owner, uint64_t scope)
	{
		if (active_) {
			fail(NS_CHRP_AUTH_BUSY);
			return false;
		}
		if (!bound_ || token != token_) {
			fail(NS_CHRP_AUTH_STALE);
			return false;
		}
		if (entry_pc != entry_pc_ || code != code_ || shape != shape_ ||
		    mapping_generation != mapping_generation_ || owner == 0 || scope == 0 ||
		    !record_owner_matches(owner, scope)) {
			fail(NS_CHRP_AUTH_IDENTITY);
			bound_ = false;
			return false;
		}
		bound_ = false;
		active_ = true;
		return true;
	}

	bool instruction_enter(uint64_t token, uint32_t pc, unsigned *record_index)
	{
		if (!active_ || token != token_) {
			fail(NS_CHRP_AUTH_STALE);
			return false;
		}
		for (unsigned i = 0; i < count_; ++i) {
			if (records_[i].ea != pc)
				continue;
			if (!records_[i].authenticated || records_[i].fault || records_[i].reject) {
				fail(NS_CHRP_AUTH_UNMATCHED_PC);
				return false;
			}
			if (records_[i].entered) {
				fail(NS_CHRP_AUTH_DUPLICATE_PC);
				return false;
			}
			records_[i].entered = 1;
			if (record_index)
				*record_index = i;
			return true;
		}
		fail(NS_CHRP_AUTH_UNMATCHED_PC);
		return false;
	}

	bool leave(uint64_t token)
	{
		if (!active_ || token != token_) {
			fail(NS_CHRP_AUTH_WRONG_LEAVE);
			return false;
		}
		active_ = false;
		clear_payload();
		return true;
	}

	void abandon()
	{
		if (staged_ || bound_ || active_)
			fail(NS_CHRP_AUTH_BUSY);
		staged_ = bound_ = active_ = false;
		clear_payload();
	}

	/* Adapter-local snapshot/register rejection has no token-shaped controller
	 * operation. Retain it as the same immutable identity failure that a bound
	 * token with mismatched certified fields would produce. */
	void refuse_identity() { fail(NS_CHRP_AUTH_IDENTITY); }

	bool staged() const { return staged_; }
	bool bound() const { return bound_; }
	bool active() const { return active_; }
	bool cache_revalidated() const { return cache_revalidated_; }
	bool incomplete() const { return first_failure_ != NS_CHRP_AUTH_OK; }
	NsChrpAuthorityFailure first_failure() const { return first_failure_; }
	uint64_t token() const { return token_; }

private:
	bool valid_records(const NsChrpAuthorityRecord *records, unsigned count,
	                   uint64_t mapping_generation) const
	{
		for (unsigned i = 0; i < count; ++i) {
			if (records[i].generation != mapping_generation)
				return false;
			/* PC is the stable index inside one canonical block. Duplicate EAs
			 * would make a generated callback ambiguous after cache reuse. */
			for (unsigned j = 0; j < i; ++j)
				if (records[j].ea == records[i].ea)
					return false;
		}
		return true;
	}

	bool record_owner_matches(uint64_t owner, uint64_t scope) const
	{
		for (unsigned i = 0; i < count_; ++i)
			if (records_[i].owner != owner || records_[i].scope != scope)
				return false;
		return true;
	}

	void fail(NsChrpAuthorityFailure failure)
	{
		if (first_failure_ == NS_CHRP_AUTH_OK)
			first_failure_ = failure;
	}

	void clear_payload()
	{
		count_ = 0;
		entry_pc_ = 0;
		code_ = 0;
		shape_ = mapping_generation_ = token_ = 0;
		cache_revalidated_ = false;
		memset(records_, 0, sizeof(records_));
	}

	uint64_t next_token_, token_, shape_, mapping_generation_;
	uint32_t entry_pc_;
	const void *code_;
	unsigned count_;
	bool staged_, bound_, active_, cache_revalidated_, poisoned_;
	NsChrpAuthorityFailure first_failure_;
	NsChrpAuthorityRecord records_[Capacity];
};

#endif
