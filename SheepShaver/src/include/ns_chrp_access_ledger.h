#ifndef NS_CHRP_ACCESS_LEDGER_H
#define NS_CHRP_ACCESS_LEDGER_H

#include <stdint.h>
#include <string.h>

enum NsChrpAccessMode : uint8_t { NS_CHRP_ACCESS_DISABLED=0, NS_CHRP_ACCESS_OFF, NS_CHRP_ACCESS_ON };
enum NsChrpAccessKind : uint8_t {
	NS_CHRP_ACCESS_IFETCH_ATTEMPT=1, NS_CHRP_ACCESS_IFETCH_RESULT,
	NS_CHRP_ACCESS_IEXEC_ENTER, NS_CHRP_ACCESS_DATA_ATTEMPT,
	NS_CHRP_ACCESS_DATA_RESULT, NS_CHRP_ACCESS_FREEZE
};
enum NsChrpAccessCaptureOutcome : uint8_t {
	NS_CHRP_ACCESS_UNMEASURED=0, NS_CHRP_ACCESS_CAPTURED,
	NS_CHRP_ACCESS_INCOMPLETE, NS_CHRP_ACCESS_DIVERGED
};
enum NsChrpAccessFailure : uint8_t {
	NS_CHRP_ACCESS_FAILURE_NONE=0, NS_CHRP_ACCESS_FAILURE_OVERFLOW,
	NS_CHRP_ACCESS_FAILURE_FETCH_ORDER, NS_CHRP_ACCESS_FAILURE_FETCH_IDENTITY,
	NS_CHRP_ACCESS_FAILURE_EXEC_WITHOUT_FETCH, NS_CHRP_ACCESS_FAILURE_EXEC_IDENTITY,
	NS_CHRP_ACCESS_FAILURE_DATA_ORDER,
	NS_CHRP_ACCESS_FAILURE_DATA_IDENTITY, NS_CHRP_ACCESS_FAILURE_RFI_BOUNDARY,
	NS_CHRP_ACCESS_FAILURE_SOURCE_FINALIZE
};
enum NsChrpAccessBacking : uint8_t {
	NS_CHRP_BACKING_UNKNOWN=0, NS_CHRP_BACKING_NATMEM_DIRECT,
	NS_CHRP_BACKING_EMU_DIRECT, NS_CHRP_BACKING_CANONICAL_SLOW
};
enum NsChrpAccessRoute : uint8_t {
	NS_CHRP_ROUTE_UNKNOWN=0, NS_CHRP_ROUTE_REAL, NS_CHRP_ROUTE_BAT,
	NS_CHRP_ROUTE_PTE, NS_CHRP_ROUTE_ROM_SEAL, NS_CHRP_ROUTE_RAM_MISS
};
/* `source_*` never shares a numeric domain with `walk_status`: an entry ISI
 * outcome and a post-entry finalization result are different producers. */
enum NsChrpAccessSourceDomain : uint8_t {
	NS_CHRP_ACCESS_SOURCE_NONE=0, NS_CHRP_ACCESS_SOURCE_WALK,
	NS_CHRP_ACCESS_SOURCE_ISI, NS_CHRP_ACCESS_SOURCE_FINALIZE
};
enum NsChrpAccessLocalCause : uint8_t {
	NS_CHRP_ACCESS_LOCAL_NONE=0, NS_CHRP_ACCESS_LOCAL_REALM,
	NS_CHRP_ACCESS_LOCAL_SEALED_PAIR, NS_CHRP_ACCESS_LOCAL_SEALED_RECEIPT,
	NS_CHRP_ACCESS_LOCAL_SHADOW_PAIR_WALK, NS_CHRP_ACCESS_LOCAL_SHADOW_MISS_RECEIPT,
	NS_CHRP_ACCESS_LOCAL_COMPLETED_CLOSURE, NS_CHRP_ACCESS_LOCAL_COMPLETED_RECEIPT,
	NS_CHRP_ACCESS_LOCAL_FINALIZE
};

struct NsChrpAccessAuthorityRef {
	uint64_t token, owner, scope, mapping_generation;
	uint32_t record_index;
};
struct NsChrpAccessEvent {
	uint32_t ordinal, instruction_pc, ea, pa, msr, relevant_sr, sdr1, record_index;
	uint64_t authority_token, authority_owner, authority_scope;
	uint32_t pte0_address, pte1_address, pte0, pte1;
	uint64_t mapping_generation;
	uint8_t kind, width, write, walk_status, fault, reject, route, backing;
	uint8_t walk_available, pa_known, backing_known, candidate_present;
	uint8_t authenticated, executed, source_domain, source_status;
	uint8_t source_fault, source_reject, transaction_present, transaction_status;
	uint8_t transaction_fault, transaction_reject, candidate_known;
	uint8_t endpoint_known, endpoint_kind;
};
struct NsChrpFetchJoin {
	uint32_t ea, detailed_index, record_index;
	uint64_t authority_token, authority_owner, authority_scope, authority_generation;
	uint8_t authenticated, fault, reject, executed;
};

template <unsigned Capacity>
struct NsChrpAccessLedger {
	NsChrpAccessMode mode;
	NsChrpAccessCaptureOutcome outcome;
	NsChrpAccessFailure first_failure;
	bool armed, frozen, overflow, fetch_pending, data_pending;
	uint32_t count, detailed_count, ifetch_attempts, ifetch_results;
	uint32_t iexec_enters, data_attempts, data_results;
	uint32_t entry_pc, freeze_pc, fetch_join_count, last_enter_pc, pending_fetch_ea;
	uint32_t pending_data_pc, pending_data_ea;
	uint8_t pending_data_width, pending_data_write, last_kind;
	/* OFF retains this bounded producer classification, never an access row. */
	uint8_t first_source_domain, first_source_status, first_source_fault,
		first_source_reject, first_walk_available, first_pa_known, first_backing_known;
	NsChrpAccessEvent events[Capacity];
	NsChrpFetchJoin fetch_joins[Capacity];

	NsChrpAccessLedger() { reset(NS_CHRP_ACCESS_DISABLED); }
	void reset(NsChrpAccessMode requested) {
		memset(this,0,sizeof(*this)); mode=requested;
		outcome=requested==NS_CHRP_ACCESS_DISABLED ? NS_CHRP_ACCESS_UNMEASURED : NS_CHRP_ACCESS_INCOMPLETE;
	}
	bool arm(uint32_t pc, bool identity_ok, bool canonical_route) {
		if (mode==NS_CHRP_ACCESS_DISABLED || armed || frozen) return false;
		entry_pc=pc;
		if (pc!=0x0020f078u || !identity_ok || !canonical_route) return false;
		armed=true; return true;
	}
	bool append(uint8_t kind, const NsChrpAccessEvent *value=0) {
		if (!armed || frozen) return false;
		if (count==Capacity) { overflow=true; fail(NS_CHRP_ACCESS_FAILURE_OVERFLOW); return false; }
		const uint32_t ordinal=count++;
		last_kind=kind;
		if (mode==NS_CHRP_ACCESS_ON) {
			NsChrpAccessEvent *e=&events[detailed_count];
			memset(e,0,sizeof(*e)); if (value) *e=*value;
			e->ordinal=ordinal; e->kind=kind; ++detailed_count;
		}
		return true;
	}
	void fail(NsChrpAccessFailure reason) {
		if (first_failure==NS_CHRP_ACCESS_FAILURE_NONE) first_failure=reason;
		outcome=NS_CHRP_ACCESS_INCOMPLETE;
	}
	bool ifetch_attempt(const NsChrpAccessEvent &value) {
		if (first_failure!=NS_CHRP_ACCESS_FAILURE_NONE) return false;
		if (fetch_pending) { fail(NS_CHRP_ACCESS_FAILURE_FETCH_ORDER); return false; }
		if (!append(NS_CHRP_ACCESS_IFETCH_ATTEMPT,&value)) return false;
		if (ifetch_attempts == 0) {
			first_source_domain=value.source_domain; first_source_status=value.source_status;
			first_source_fault=value.source_fault; first_source_reject=value.source_reject;
			first_walk_available=value.walk_available; first_pa_known=value.pa_known;
			first_backing_known=value.backing_known;
		}
		pending_fetch_ea=value.ea; fetch_pending=true;
		++ifetch_attempts; return true;
	}
	bool ifetch_result(const NsChrpAccessEvent &value) {
		NsChrpAccessAuthorityRef none={};
		return ifetch_result_authorized(value,none);
	}
	bool ifetch_result_authorized(const NsChrpAccessEvent &value,
	                             const NsChrpAccessAuthorityRef &authority) {
		if (first_failure!=NS_CHRP_ACCESS_FAILURE_NONE) return false;
		if (!fetch_pending || ifetch_attempts!=ifetch_results+1) { fail(NS_CHRP_ACCESS_FAILURE_FETCH_ORDER); return false; }
		if (pending_fetch_ea!=value.ea) { fail(NS_CHRP_ACCESS_FAILURE_FETCH_IDENTITY); return false; }
		if (last_kind!=NS_CHRP_ACCESS_IFETCH_ATTEMPT) { fail(NS_CHRP_ACCESS_FAILURE_FETCH_ORDER); return false; }
		if (fetch_join_count==Capacity) { overflow=true; fail(NS_CHRP_ACCESS_FAILURE_OVERFLOW); return false; }
		/* The fetch event's mapping_generation is an observed translation fact.
		 * Keep it intact; authority generation is a distinct join field. */
		if (authority.token != 0 &&
		    value.mapping_generation != authority.mapping_generation) {
			fail(NS_CHRP_ACCESS_FAILURE_FETCH_IDENTITY); return false;
		}
		for (uint32_t i=0;i<fetch_join_count;++i) {
			const NsChrpFetchJoin &prior=fetch_joins[i];
			if (authority.token != 0 && prior.ea==value.ea &&
			    prior.record_index==authority.record_index &&
			    prior.authority_token==authority.token &&
			    prior.authority_owner==authority.owner &&
			    prior.authority_scope==authority.scope &&
			    prior.authority_generation==authority.mapping_generation) {
				fail(NS_CHRP_ACCESS_FAILURE_FETCH_IDENTITY); return false;
			}
		}
		NsChrpAccessEvent retained=value;
		retained.record_index=authority.record_index; retained.authority_token=authority.token;
		retained.authority_owner=authority.owner; retained.authority_scope=authority.scope;
		if (!append(NS_CHRP_ACCESS_IFETCH_RESULT,&retained)) return false;
		NsChrpFetchJoin &join=fetch_joins[fetch_join_count++];
		join.ea=value.ea; join.record_index=authority.record_index;
		join.authority_token=authority.token; join.authority_owner=authority.owner;
		join.authority_scope=authority.scope; join.authority_generation=authority.mapping_generation;
		join.authenticated=value.authenticated; join.fault=value.fault; join.reject=value.reject; join.executed=0;
		join.detailed_index=mode==NS_CHRP_ACCESS_ON ? detailed_count-1 : Capacity;
		fetch_pending=false;
		++ifetch_results; return true;
	}
	bool instruction_enter(uint32_t pc) {
		NsChrpAccessAuthorityRef none={};
		return instruction_enter_authorized(pc,none);
	}
	bool instruction_enter_authorized(uint32_t pc,
	                                const NsChrpAccessAuthorityRef &authority) {
		if (first_failure!=NS_CHRP_ACCESS_FAILURE_NONE) return false;
		if (fetch_pending || data_pending) { fail(NS_CHRP_ACCESS_FAILURE_FETCH_ORDER); return false; }
		bool same_pc=false; int found=-1;
		for (int i=(int)fetch_join_count-1;i>=0;--i) {
			const NsChrpFetchJoin &join=fetch_joins[i];
			if (join.ea!=pc) continue;
			if (join.authenticated && !join.fault && !join.reject && !join.executed)
				same_pc=true;
			if (join.authenticated && !join.fault && !join.reject && !join.executed &&
			    join.record_index==authority.record_index &&
			    join.authority_token==authority.token &&
			    join.authority_owner==authority.owner &&
			    join.authority_scope==authority.scope &&
			    join.authority_generation==authority.mapping_generation) { found=i; break; }
		}
		if (found<0) { fail(same_pc ? NS_CHRP_ACCESS_FAILURE_EXEC_IDENTITY : NS_CHRP_ACCESS_FAILURE_EXEC_WITHOUT_FETCH); return false; }
		NsChrpAccessEvent value={}; value.instruction_pc=pc; value.ea=pc;
		value.record_index=authority.record_index; value.authority_token=authority.token;
		value.authority_owner=authority.owner; value.authority_scope=authority.scope;
		value.mapping_generation=authority.mapping_generation;
		if (!append(NS_CHRP_ACCESS_IEXEC_ENTER,&value)) return false;
		fetch_joins[found].executed=1; last_enter_pc=pc;
		if (mode==NS_CHRP_ACCESS_ON && fetch_joins[found].detailed_index<detailed_count)
			events[fetch_joins[found].detailed_index].executed=1;
		++iexec_enters; return true;
	}
	bool data_attempt(const NsChrpAccessEvent &value) {
		if (first_failure!=NS_CHRP_ACCESS_FAILURE_NONE) return false;
		if (fetch_pending) { fail(NS_CHRP_ACCESS_FAILURE_FETCH_ORDER); return false; }
		if (data_pending) { fail(NS_CHRP_ACCESS_FAILURE_DATA_ORDER); return false; }
		if (!append(NS_CHRP_ACCESS_DATA_ATTEMPT,&value)) return false;
		pending_data_pc=value.instruction_pc; pending_data_ea=value.ea;
		pending_data_width=value.width; pending_data_write=value.write;
		data_pending=true; ++data_attempts; return true;
	}
	bool data_result(const NsChrpAccessEvent &value) {
		if (first_failure!=NS_CHRP_ACCESS_FAILURE_NONE) return false;
		if (!data_pending) { fail(NS_CHRP_ACCESS_FAILURE_DATA_ORDER); return false; }
		if (value.instruction_pc!=pending_data_pc || value.ea!=pending_data_ea ||
		    value.width!=pending_data_width || value.write!=pending_data_write) {
			fail(NS_CHRP_ACCESS_FAILURE_DATA_IDENTITY); return false;
		}
		if (!append(NS_CHRP_ACCESS_DATA_RESULT,&value)) return false;
		data_pending=false; ++data_results; return true;
	}
	void freeze(uint32_t pc) {
		if (!armed || frozen) return;
		freeze_pc=pc;
		if (pc!=0x0020f0b4u || last_enter_pc!=pc || fetch_pending || data_pending || overflow ||
		    ifetch_attempts!=ifetch_results || iexec_enters==0)
			fail(NS_CHRP_ACCESS_FAILURE_RFI_BOUNDARY);
		else if (first_failure==NS_CHRP_ACCESS_FAILURE_NONE)
			outcome=NS_CHRP_ACCESS_CAPTURED;
		append(NS_CHRP_ACCESS_FREEZE); frozen=true;
	}
};
#endif
