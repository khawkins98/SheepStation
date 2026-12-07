#ifndef NS_BOOT3_TRANSACTION_RECEIPT_H
#define NS_BOOT3_TRANSACTION_RECEIPT_H

#include <stdint.h>

enum NsBoot3A81fPredicate {
	NS_BOOT3_A81F_BOUNDS = 1u << 0,
	NS_BOOT3_A81F_REQUEST_SIG = 1u << 1,
	NS_BOOT3_A81F_RETURN_SIG = 1u << 2,
	NS_BOOT3_A81F_EPILOGUE_SIG = 1u << 3,
	NS_BOOT3_A81F_HASH = 1u << 4,
	NS_BOOT3_A81F_ID = 1u << 5,
	NS_BOOT3_A81F_TYPE = 1u << 6,
	NS_BOOT3_A81F_RESULT_SLOT = 1u << 7,
	NS_BOOT3_A81F_ALL = 0xffu
};

static inline uint32_t NsBoot3A81fMask(bool bounds, bool request_sig,
	bool return_sig, bool epilogue_sig, bool hash, bool id, bool type,
	bool result_slot)
{
	return (bounds ? NS_BOOT3_A81F_BOUNDS : 0u) |
		(request_sig ? NS_BOOT3_A81F_REQUEST_SIG : 0u) |
		(return_sig ? NS_BOOT3_A81F_RETURN_SIG : 0u) |
		(epilogue_sig ? NS_BOOT3_A81F_EPILOGUE_SIG : 0u) |
		(hash ? NS_BOOT3_A81F_HASH : 0u) | (id ? NS_BOOT3_A81F_ID : 0u) |
		(type ? NS_BOOT3_A81F_TYPE : 0u) |
		(result_slot ? NS_BOOT3_A81F_RESULT_SLOT : 0u);
}

static inline bool NsBoot3A81fExact(uint32_t mask)
{
	return (mask & NS_BOOT3_A81F_ALL) == NS_BOOT3_A81F_ALL;
}

enum NsCandidateSystemLoaderStage {
	NS_CSL_IDLE = 0, NS_CSL_INITRES_REQUEST,
	NS_CSL_INITRES_COMPLETE, NS_CSL_BOOT2_REQUEST, NS_CSL_BOOT2_COMPLETE,
	NS_CSL_BOOT2_A025_REQUEST, NS_CSL_BOOT2_CONSUMED,
	NS_CSL_BOOT2_RELOC_REQUEST, NS_CSL_BOOT2_RELOC_COMPLETE,
	NS_CSL_BOOT2_MAP_REQUEST, NS_CSL_BOOT2_REFNUM, NS_CSL_BOOT3_REQUEST,
	NS_CSL_BOOT3_COMPLETE
};

struct NsCandidateLoaderEntryTuple {
	uint32_t base, a7, d7, bpc;
};

enum {
	NS_CSL_PREEXEC_LANDMARKS = 35,
	NS_CSL_PREEXEC_RECORDS = 32
};

static inline uint16_t NsCandidateLoaderPreexecLandmarkOffset(unsigned index)
{
	static const uint16_t offsets[NS_CSL_PREEXEC_LANDMARKS] = {
		0x08au,0x0d6u,0x0bcu,0x0c0u,0x0d2u,0x0fau,0x104u,0x106u,
		0x110u,0x112u,0x120u,0x122u,0x126u,0x128u,0x12cu,0x12eu,
		0x136u,0x138u,0x142u,0x144u,0x150u,0x15cu,0x15eu,0x160u,
		0x162u,0x164u,0x166u,0x176u,0x178u,0x17au,0x17eu,0x180u,
		0x186u,0x18au,0x18eu
	};
	return index < NS_CSL_PREEXEC_LANDMARKS ? offsets[index] : 0u;
}

static inline int NsCandidateLoaderPreexecLandmarkIndex(uint16_t offset)
{
	for (unsigned i = 0; i < NS_CSL_PREEXEC_LANDMARKS; ++i)
		if (NsCandidateLoaderPreexecLandmarkOffset(i) == offset) return (int)i;
	return -1;
}

struct NsCandidateLoaderPreexecRecord {
	uint64_t seq;
	uint16_t offset;
	uint32_t bpc, a7, d0, d1, d6, d7, a0, a4;
};

enum NsCandidateRawReturnedChainPhase {
	NS_CSL_RAW_RETURN_BOOT2 = 0,
	NS_CSL_RAW_RETURN_BOOT3
};

enum NsCandidateRawReturnedChainMask {
	NS_CSL_RAW_SLOT_BOUNDED = 1u << 0,
	NS_CSL_RAW_HANDLE_NONNIL = 1u << 1,
	NS_CSL_RAW_HANDLE_CELL_BOUNDED = 1u << 2,
	NS_CSL_RAW_BODY_NONNIL = 1u << 3,
	NS_CSL_RAW_EXTENT_BOUNDED = 1u << 4,
	NS_CSL_RAW_HASH_OBSERVED = 1u << 5,
	NS_CSL_RAW_HASH_MATCH = 1u << 6,
	NS_CSL_RAW_ALL = 0x7fu
};

enum NsCandidateRawReturnedChainFailure {
	NS_CSL_RAW_SLOT_OOB = 0,
	NS_CSL_RAW_NIL_HANDLE,
	NS_CSL_RAW_HANDLE_OOB,
	NS_CSL_RAW_NIL_BODY,
	NS_CSL_RAW_BODY_OOB,
	NS_CSL_RAW_HASH_MISMATCH,
	NS_CSL_RAW_PASS
};

static inline const char *NsCandidateRawReturnedChainFailureName(
	NsCandidateRawReturnedChainFailure failure)
{
	static const char *const names[] = {"SLOT_OOB", "NIL_HANDLE", "HANDLE_OOB",
		"NIL_BODY", "BODY_OOB", "HASH_MISMATCH", "PASS"};
	return (unsigned)failure < sizeof(names) / sizeof(names[0]) ?
		names[(unsigned)failure] : "INVALID";
}

static inline NsCandidateRawReturnedChainFailure
NsCandidateRawReturnedChainFirstFailure(uint32_t mask)
{
	if (!(mask & NS_CSL_RAW_SLOT_BOUNDED)) return NS_CSL_RAW_SLOT_OOB;
	if (!(mask & NS_CSL_RAW_HANDLE_NONNIL)) return NS_CSL_RAW_NIL_HANDLE;
	if (!(mask & NS_CSL_RAW_HANDLE_CELL_BOUNDED)) return NS_CSL_RAW_HANDLE_OOB;
	if (!(mask & NS_CSL_RAW_BODY_NONNIL)) return NS_CSL_RAW_NIL_BODY;
	if (!(mask & NS_CSL_RAW_EXTENT_BOUNDED)) return NS_CSL_RAW_BODY_OOB;
	if (!(mask & NS_CSL_RAW_HASH_OBSERVED) || !(mask & NS_CSL_RAW_HASH_MATCH))
		return NS_CSL_RAW_HASH_MISMATCH;
	return NS_CSL_RAW_PASS;
}

static inline bool NsCandidateRawReturnedChainExtentBounded(uint32_t ram_base,
	uint32_t ram_size, uint32_t body, uint32_t bytes)
{
	/* The widened sum deliberately rejects wraparound; this receipt describes
	 * raw guest pointers and must neither repair nor normalize them. */
	const uint64_t body_end = (uint64_t)body + bytes;
	return body >= ram_base && body_end <= UINT64_C(0x100000000) &&
		body_end <= (uint64_t)ram_base + ram_size;
}

struct NsCandidateRawReturnedChainRow {
	NsCandidateRawReturnedChainPhase phase;
	uint32_t base, pc, result_slot, raw_handle, raw_body;
	bool raw_handle_valid, raw_body_valid;
	uint32_t ram_base, ram_size, expected_size;
	uint32_t observed_hash, expected_hash, mask;
	bool observed_hash_valid;
	/* These are observations from the shared Figment extent validator, not a
	 * second decoder.  Keeping the raw header and authenticated logical size in
	 * the row prevents an assumed resource-file size from licensing a read past
	 * the Handle-owned payload. */
	bool extent_checked, extent_valid, raw_header_valid;
	uint32_t extent_result, raw_mp12, raw_mp8, raw_mp4, owned_size;
	uint32_t owned_hash;
	bool owned_hash_valid;
	uint8_t owned_prefix[16], owned_suffix[16];
	unsigned owned_prefix_count, owned_suffix_count;
	NsCandidateRawReturnedChainFailure first_failure;
	uint8_t raw_body_bytes[16];
	unsigned raw_body_bytes_count;
	NsCandidateRawReturnedChainRow() : phase(NS_CSL_RAW_RETURN_BOOT2), base(0), pc(0),
		result_slot(0), raw_handle(0), raw_body(0), raw_handle_valid(false), raw_body_valid(false),
		ram_base(0), ram_size(0), expected_size(0), observed_hash(0), expected_hash(0),
		mask(0), observed_hash_valid(false), extent_checked(false), extent_valid(false),
		raw_header_valid(false), extent_result(0), raw_mp12(0), raw_mp8(0), raw_mp4(0),
		owned_size(0), owned_hash(0), owned_hash_valid(false), owned_prefix{}, owned_suffix{},
		owned_prefix_count(0), owned_suffix_count(0), first_failure(NS_CSL_RAW_SLOT_OOB),
		raw_body_bytes{}, raw_body_bytes_count(0) {}
};

enum { NS_CSL_OWNED_EXTENT_DIAGNOSTIC_CAP = 1024u * 1024u };

static inline uint32_t NsCandidateOwnedExtentFnv1a(const uint8_t *bytes,
	uint32_t size)
{
	uint32_t hash = 2166136261u;
	for (uint32_t i = 0; i < size; ++i)
		hash = (hash ^ bytes[i]) * 16777619u;
	return hash;
}

/* Consume only an extent already authenticated by NsC5PtchHandleExtent.  The
 * one-MiB ceiling is diagnostic policy, not a guest size repair: callers must
 * report a larger authentic extent as unavailable instead of truncating it. */
static inline bool NsCandidateOwnedExtentFingerprint(const uint8_t *bytes,
	uint32_t owned_size, uint32_t *hash_out, uint8_t prefix[16],
	unsigned *prefix_count_out, uint8_t suffix[16], unsigned *suffix_count_out)
{
	if (!bytes || !owned_size || owned_size > NS_CSL_OWNED_EXTENT_DIAGNOSTIC_CAP ||
	    !hash_out || !prefix || !prefix_count_out || !suffix || !suffix_count_out)
		return false;
	const unsigned prefix_count = owned_size < 16u ? owned_size : 16u;
	const unsigned suffix_count = prefix_count;
	for (unsigned i = 0; i < prefix_count; ++i) prefix[i] = bytes[i];
	const uint32_t suffix_start = owned_size - suffix_count;
	for (unsigned i = 0; i < suffix_count; ++i) suffix[i] = bytes[suffix_start + i];
	*hash_out = NsCandidateOwnedExtentFnv1a(bytes, owned_size);
	*prefix_count_out = prefix_count;
	*suffix_count_out = suffix_count;
	return true;
}

static inline bool NsCandidateRawReturnedChainAuthenticatedExtent(
	const NsCandidateRawReturnedChainRow &row)
{
	return row.extent_checked && row.extent_valid && row.raw_header_valid &&
		row.owned_size && row.owned_size <= NS_CSL_OWNED_EXTENT_DIAGNOSTIC_CAP &&
		row.owned_hash_valid &&
		row.owned_prefix_count == (row.owned_size < 16u ? row.owned_size : 16u) &&
		row.owned_suffix_count == (row.owned_size < 16u ? row.owned_size : 16u);
}

static inline bool NsCandidateAuthenticatedExtentMatches(
	const NsCandidateRawReturnedChainRow &row, uint32_t known_size,
	uint32_t known_hash)
{
	return known_size && NsCandidateRawReturnedChainAuthenticatedExtent(row) &&
		row.owned_size == known_size && row.owned_hash == known_hash;
}

enum NsCandidateRawReturnedChainRecordResult {
	NS_CSL_RAW_RECORD_NEW = 0,
	NS_CSL_RAW_RECORD_DEDUP,
	NS_CSL_RAW_RECORD_DROPPED
};

struct NsCandidateRawReturnedChainReceipt {
	uint64_t total, dedup, dropped;
	NsCandidateRawReturnedChainRow rows[8];
	unsigned count;
	NsCandidateRawReturnedChainReceipt() : total(0), dedup(0), dropped(0), rows{}, count(0) {}
	NsCandidateRawReturnedChainRecordResult record(const NsCandidateRawReturnedChainRow &row) {
		++total;
		for (unsigned i = 0; i < count; ++i) {
			const NsCandidateRawReturnedChainRow &seen = rows[i];
			if (seen.phase == row.phase && seen.base == row.base && seen.pc == row.pc &&
			    seen.result_slot == row.result_slot &&
			    seen.raw_handle == row.raw_handle && seen.raw_body == row.raw_body &&
			    seen.mask == row.mask && seen.raw_handle_valid == row.raw_handle_valid &&
			    seen.raw_body_valid == row.raw_body_valid &&
			    seen.observed_hash_valid == row.observed_hash_valid &&
			    seen.observed_hash == row.observed_hash &&
			    seen.extent_checked == row.extent_checked &&
			    seen.extent_valid == row.extent_valid &&
			    seen.raw_header_valid == row.raw_header_valid &&
			    seen.extent_result == row.extent_result &&
			    seen.raw_mp12 == row.raw_mp12 && seen.raw_mp8 == row.raw_mp8 &&
			    seen.raw_mp4 == row.raw_mp4 && seen.owned_size == row.owned_size &&
			    seen.owned_hash_valid == row.owned_hash_valid &&
			    seen.owned_hash == row.owned_hash) {
				++dedup; return NS_CSL_RAW_RECORD_DEDUP;
			}
		}
		if (count >= sizeof(rows) / sizeof(rows[0])) { ++dropped; return NS_CSL_RAW_RECORD_DROPPED; }
		rows[count++] = row;
		return NS_CSL_RAW_RECORD_NEW;
	}
};

static inline bool NsCandidateRawReturnedChainPass(const NsCandidateRawReturnedChainRow &row)
{
	return row.mask == NS_CSL_RAW_ALL && row.first_failure == NS_CSL_RAW_PASS;
}

static inline bool NsCandidateRawReturnedChainSameContinuation(
	const NsCandidateRawReturnedChainRow &first,
	const NsCandidateRawReturnedChainRow &repeat)
{
	/* The receipt dedup key is deliberately compact. Transaction dedup needs
	 * the complete owned callback tuple, so a callback from another image/PC is
	 * never mistaken for the same pre-retirement host callback. */
	return first.phase == repeat.phase && first.base == repeat.base &&
		first.pc == repeat.pc && first.result_slot == repeat.result_slot &&
		first.raw_handle_valid == repeat.raw_handle_valid &&
		first.raw_handle == repeat.raw_handle && first.raw_body_valid == repeat.raw_body_valid &&
		first.raw_body == repeat.raw_body && first.mask == repeat.mask &&
		first.observed_hash_valid == repeat.observed_hash_valid &&
		first.observed_hash == repeat.observed_hash &&
		first.extent_checked == repeat.extent_checked &&
		first.extent_valid == repeat.extent_valid &&
		first.raw_header_valid == repeat.raw_header_valid &&
		first.extent_result == repeat.extent_result &&
		first.raw_mp12 == repeat.raw_mp12 && first.raw_mp8 == repeat.raw_mp8 &&
		first.raw_mp4 == repeat.raw_mp4 && first.owned_size == repeat.owned_size &&
		first.owned_hash_valid == repeat.owned_hash_valid &&
		first.owned_hash == repeat.owned_hash;
}

enum NsCandidateInFlightRequest {
	NS_CSL_REQUEST_NONE = 0,
	NS_CSL_REQUEST_BOOT1_A9A0,
	NS_CSL_REQUEST_BOOT2_A025,
	NS_CSL_REQUEST_BOOT2_A998,
	NS_CSL_REQUEST_BOOT2_A81F
};

struct NsCandidateSystemLoaderReceipt {
	NsCandidateSystemLoaderStage stage;
	uint32_t base, a995_fault_pc, initres_result_slot;
	uint32_t boot2_request_slot, boot2_result_slot, boot2_handle, boot2_body, boot2_consume_slot;
	uint32_t boot2_copy_source, boot2_copy_destination, boot2_copy_length, boot2_copy_hash;
	uint32_t boot2_relocated_origin;
	uint32_t a998_arg_slot, init_sys_handle, init_sys_body;
	uint32_t boot3_request_slot, boot3_result_slot, boot3_handle, boot3_body;
	int16_t initres_refnum, boot2_refnum;
	uint64_t rejects, ambiguities, preexec_roots, canonical_dedup, continuation_dedup;
	uint64_t in_flight_dedup;
	uint64_t dispatcher_a995_corroborated, dispatcher_a81f_corroborated;
	uint64_t boot3_d0_exact;
	NsCandidateInFlightRequest in_flight_request;
	uint32_t in_flight_base, in_flight_a7, in_flight_arg0, in_flight_arg1;
	uint64_t entry_liveness_total, entry_liveness_dropped;
	NsCandidateLoaderEntryTuple entry_liveness[8];
	unsigned entry_liveness_count;
	uint64_t preexec_observed, preexec_consecutive_dedup, preexec_dropped;
	uint64_t preexec_landmark_hits[NS_CSL_PREEXEC_LANDMARKS];
	NsCandidateLoaderPreexecRecord preexec[NS_CSL_PREEXEC_RECORDS];
	unsigned preexec_count;
	uint16_t preexec_last_offset;
	uint16_t preexec_dedup_offset;
	bool preexec_last_offset_valid, preexec_dedup_offset_valid;
	NsCandidateRawReturnedChainRow boot2_return, boot3_return;
	bool boot2_return_valid, boot3_return_valid;
	bool failed_closed;
	NsCandidateSystemLoaderReceipt() : stage(NS_CSL_IDLE), base(0),
		a995_fault_pc(0), initres_result_slot(0), boot2_request_slot(0), boot2_result_slot(0),
		boot2_handle(0), boot2_body(0), boot2_consume_slot(0), boot2_copy_source(0),
		boot2_copy_destination(0), boot2_copy_length(0), boot2_copy_hash(0),
		boot2_relocated_origin(0), a998_arg_slot(0),
		init_sys_handle(0), init_sys_body(0), boot3_request_slot(0), boot3_result_slot(0),
		boot3_handle(0), boot3_body(0), initres_refnum(0), boot2_refnum(0), rejects(0),
		ambiguities(0), preexec_roots(0), canonical_dedup(0), continuation_dedup(0), in_flight_dedup(0),
		dispatcher_a995_corroborated(0), dispatcher_a81f_corroborated(0), boot3_d0_exact(0),
		in_flight_request(NS_CSL_REQUEST_NONE), in_flight_base(0), in_flight_a7(0),
		in_flight_arg0(0), in_flight_arg1(0),
		entry_liveness_total(0), entry_liveness_dropped(0), entry_liveness{},
		entry_liveness_count(0), preexec_observed(0), preexec_consecutive_dedup(0),
		preexec_dropped(0), preexec_landmark_hits{}, preexec{}, preexec_count(0),
		preexec_last_offset(0), preexec_dedup_offset(0), preexec_last_offset_valid(false),
		preexec_dedup_offset_valid(false), boot2_return{}, boot3_return{},
		boot2_return_valid(false), boot3_return_valid(false), failed_closed(false) {}
	bool step(NsCandidateSystemLoaderStage from, NsCandidateSystemLoaderStage to) {
		if (failed_closed || stage != from) { ++rejects; return false; }
		stage = to; return true;
	}
	void refuse() { ++rejects; failed_closed = true; }
	void ambiguous() { ++ambiguities; failed_closed = true; }
	void completed_return_record(const NsCandidateRawReturnedChainRow &row) {
		if (row.phase == NS_CSL_RAW_RETURN_BOOT2) {
			boot2_return = row; boot2_return_valid = true;
		} else {
			boot3_return = row; boot3_return_valid = true;
		}
	}
	bool completed_return_seen(const NsCandidateRawReturnedChainRow &row) {
		const NsCandidateRawReturnedChainRow *first = row.phase == NS_CSL_RAW_RETURN_BOOT2 ?
			&boot2_return : &boot3_return;
		const bool valid = row.phase == NS_CSL_RAW_RETURN_BOOT2 ?
			boot2_return_valid : boot3_return_valid;
		if (valid && NsCandidateRawReturnedChainSameContinuation(*first, row)) {
			++continuation_dedup; return true;
		}
		ambiguous(); return false;
	}
	void entry_liveness_seen(uint32_t observed_base, uint32_t observed_a7,
		uint32_t observed_d7, uint32_t observed_bpc) {
		/* JIT/interpreter block entry can redispatch before retirement. Keep this
		 * bounded census for liveness only: it must never own or reject a call. */
		++entry_liveness_total;
		for (unsigned i = 0; i < entry_liveness_count; ++i) {
			const NsCandidateLoaderEntryTuple &e = entry_liveness[i];
			if (e.base == observed_base && e.a7 == observed_a7 &&
			    e.d7 == observed_d7 && e.bpc == observed_bpc)
				return;
		}
		if (entry_liveness_count >= sizeof(entry_liveness) / sizeof(entry_liveness[0])) {
			++entry_liveness_dropped; return;
		}
		entry_liveness[entry_liveness_count++] = {observed_base, observed_a7,
			observed_d7, observed_bpc};
	}
	void preexec_seen(unsigned landmark, uint32_t observed_bpc, uint32_t observed_a7,
		uint32_t observed_d0, uint32_t observed_d1, uint32_t observed_d6,
		uint32_t observed_d7, uint32_t observed_a0, uint32_t observed_a4) {
		if (landmark >= NS_CSL_PREEXEC_LANDMARKS) return;
		const uint16_t offset = NsCandidateLoaderPreexecLandmarkOffset(landmark);
		/* Host callbacks may repeat before the 68k instruction retires. This
		 * records observed preexec transitions only, never receipt semantics. */
		if (preexec_dedup_offset_valid && preexec_dedup_offset == offset) {
			++preexec_consecutive_dedup; return;
		}
		preexec_last_offset = offset; preexec_last_offset_valid = true;
		preexec_dedup_offset = offset; preexec_dedup_offset_valid = true;
		++preexec_observed; ++preexec_landmark_hits[landmark];
		if (preexec_count >= NS_CSL_PREEXEC_RECORDS) {
			++preexec_dropped; return;
		}
		preexec[preexec_count++] = {preexec_observed, offset, observed_bpc,
			observed_a7, observed_d0, observed_d1, observed_d6, observed_d7,
			observed_a0, observed_a4};
	}
	void preexec_callback_gap() { preexec_dedup_offset_valid = false; }
	bool begin_in_flight_request(NsCandidateInFlightRequest request,
		uint32_t observed_base, uint32_t observed_a7, uint32_t arg0, uint32_t arg1) {
		if (failed_closed || request == NS_CSL_REQUEST_NONE || !observed_base || !observed_a7) {
			++rejects; return false;
		}
		if (in_flight_request == NS_CSL_REQUEST_NONE) {
			in_flight_request = request; in_flight_base = observed_base;
			in_flight_a7 = observed_a7; in_flight_arg0 = arg0; in_flight_arg1 = arg1;
			return true;
		}
		if (in_flight_request == request && in_flight_base == observed_base &&
		    in_flight_a7 == observed_a7 && in_flight_arg0 == arg0 &&
		    in_flight_arg1 == arg1) {
			++in_flight_dedup; return false;
		}
		ambiguous(); return false;
	}
	bool finish_in_flight_request(NsCandidateInFlightRequest request) {
		if (failed_closed || in_flight_request != request) { ++rejects; return false; }
		in_flight_request = NS_CSL_REQUEST_NONE;
		in_flight_base = in_flight_a7 = in_flight_arg0 = in_flight_arg1 = 0;
		return true;
	}
	bool root_initres(uint32_t observed_base, uint32_t fault_pc, uint32_t result_slot) {
		if (failed_closed || !observed_base || observed_base > UINT32_MAX - 0x164u ||
		    fault_pc != observed_base + 0x164u || !result_slot) {
			++rejects; return false;
		}
		if (stage == NS_CSL_IDLE) {
			base = observed_base; a995_fault_pc = fault_pc;
			initres_result_slot = result_slot; stage = NS_CSL_INITRES_REQUEST; ++preexec_roots;
			return true;
		}
		if (stage == NS_CSL_INITRES_REQUEST && base == observed_base &&
		    a995_fault_pc == fault_pc && initres_result_slot == result_slot) {
			++canonical_dedup;
			return false; /* Same pre-exec tuple; do not count a second transaction. */
		}
		ambiguous(); return false;
	}
	void dispatcher_a995_seen(uint32_t observed_base, uint32_t fault_pc,
		uint32_t caller_sp) {
		if (base == observed_base && a995_fault_pc == fault_pc &&
		    caller_sp == initres_result_slot && stage >= NS_CSL_INITRES_REQUEST)
			++dispatcher_a995_corroborated;
	}
	void dispatcher_a81f_seen(uint32_t observed_base, uint32_t fault_pc,
		uint32_t caller_sp) {
		if (boot2_relocated_origin && observed_base == boot2_relocated_origin &&
		    fault_pc == boot2_relocated_origin + 0x5feu &&
		    caller_sp == boot3_request_slot && stage >= NS_CSL_BOOT3_REQUEST)
			++dispatcher_a81f_corroborated;
	}
};

static inline bool NsCandidateRelocatedCopyOwned(uint32_t relocated_origin,
	uint32_t copy_destination, uint32_t copy_length, uint32_t expected_hash,
	uint32_t observed_hash)
{
	return relocated_origin && relocated_origin <= UINT32_MAX - 0x18u &&
		copy_destination == relocated_origin + 0x18u && copy_length == 0x782u &&
		expected_hash && observed_hash == expected_hash;
}

static inline bool NsCandidateOwnedHandle(uint32_t expected_handle,
	uint32_t observed_handle, uint32_t expected_body, uint32_t reread_body)
{
	return expected_handle && observed_handle == expected_handle &&
		expected_body && reread_body == expected_body;
}

static inline bool NsCandidateA0A3OwnHandle(uint32_t expected_handle,
	uint32_t observed_a0, uint32_t observed_a3, uint32_t expected_body,
	uint32_t reread_body)
{
	return expected_handle && observed_a0 == expected_handle &&
		observed_a3 == expected_handle && expected_body && reread_body == expected_body;
}

static inline bool NsCandidateA7Owns(uint32_t expected_slot, uint32_t observed_a7)
{
	return expected_slot && observed_a7 == expected_slot;
}

static inline bool NsCandidatePostWordA7Owns(uint32_t argument_slot,
	uint32_t observed_a7)
{
	return argument_slot && argument_slot <= UINT32_MAX - 2u &&
		observed_a7 == argument_slot + 2u;
}

static inline bool NsCandidateResultA7Owns(uint32_t request_slot,
	uint32_t observed_a7)
{
	return request_slot && request_slot <= UINT32_MAX - 6u &&
		observed_a7 == request_slot + 6u;
}

static inline bool NsCandidateWholeHashOwnedHandle(uint32_t handle,
	uint32_t body, uint32_t body_size, uint32_t observed_hash,
	uint32_t expected_hash)
{
	return handle && body && body_size && observed_hash == expected_hash;
}

static inline bool NsCandidateResultSlotPointerChain(uint32_t result_slot,
	uint32_t handle, uint32_t body, uint32_t body_size, uint32_t observed_hash,
	uint32_t expected_hash)
{
	return result_slot && NsCandidateWholeHashOwnedHandle(handle, body, body_size,
		observed_hash, expected_hash);
}

static inline bool NsCandidateSameSysMapHandle(uint32_t init_handle,
	uint32_t observed_handle)
{
	/* A Handle's master-pointer cell is its identity; the block it names is
	 * movable.  The caller must separately validate the freshly reread body. */
	return init_handle && observed_handle == init_handle;
}

static inline bool NsCandidateMapIdentity(uint32_t ram_base, uint32_t ram_size,
	uint32_t top_handle, uint32_t top_body, uint32_t sys_handle, uint32_t sys_body)
{
	const uint64_t end=(uint64_t)ram_base+ram_size;
	return top_handle>=ram_base && (uint64_t)top_handle+4u<=end &&
		top_body>=ram_base && top_body<end && sys_handle>=ram_base &&
		(uint64_t)sys_handle+4u<=end && sys_body>=ram_base && sys_body<end;
}

static inline const char *NsCandidateSystemLoaderStageName(NsCandidateSystemLoaderStage s)
{
	static const char *const names[] = {"IDLE","INITRES-REQUEST",
		"INITRES-COMPLETE","BOOT2-REQUEST","BOOT2-COMPLETE","BOOT2-A025-REQUEST",
		"BOOT2-CONSUMED","BOOT2-RELOC-REQUEST","BOOT2-RELOC-COMPLETE",
		"BOOT2-MAP-REQUEST","BOOT2-REFNUM","BOOT3-REQUEST",
		"BOOT3-COMPLETE"};
	return (unsigned)s < sizeof(names)/sizeof(names[0]) ? names[(unsigned)s] : "INVALID";
}

enum NsBoot3TransactionStage {
	NS_BOOT3_TX_IDLE = 0,
	NS_BOOT3_TX_BOOT2_REQUEST,
	NS_BOOT3_TX_BOOT3_CONSUMED,
	NS_BOOT3_TX_RELOCATION,
	NS_BOOT3_TX_C5_PTCH,
	NS_BOOT3_TX_C5_OWNED_TARGET_FETCH,
	NS_BOOT3_TX_C5_PAYLOAD_RETURN,
	NS_BOOT3_TX_C5_HELPER_RTS,
	NS_BOOT3_TX_C5_CALLER_CONT,
	NS_BOOT3_TX_C8_GETVOL,
	NS_BOOT3_TX_C8_POST
};

enum NsBoot3PreexecBridgeStage {
	NS_BOOT3_BRIDGE_IDLE = 0,
	NS_BOOT3_BRIDGE_ADOPTED,
	NS_BOOT3_BRIDGE_A025_REQUEST,
	NS_BOOT3_BRIDGE_A025_COMPLETE,
	NS_BOOT3_BRIDGE_A02E_REQUEST,
	NS_BOOT3_BRIDGE_A02E_COMPLETE
};

enum {
	NS_BOOT3_V0228_RESOURCE_LENGTH = 0xd708u,
	NS_BOOT3_V0228_COPY_LENGTH = 0xd60eu,
	NS_BOOT3_V0228_TAIL_ENTRY_OFFSET = 0x856u,
	NS_BOOT3_V0228_TAIL_END_OFFSET = 0xd708u,
	NS_BOOT3_V0228_TAIL_COPY_LENGTH = 0xceb2u
};

enum NsBoot3TailGeneration {
	NS_BOOT3_TAIL_UNSET = 0,
	NS_BOOT3_TAIL_DIRECT_READY,
	NS_BOOT3_TAIL_COPY_REQUEST,
	NS_BOOT3_TAIL_COPY_READY
};

static inline bool NsBoot3OffsetAddress(uint32_t origin, uint32_t offset,
	uint32_t *address)
{
	const uint64_t sum = (uint64_t)origin + offset;
	if (sum > 0xffffffffu) return false;
	if (address) *address = (uint32_t)sum;
	return true;
}

static inline bool NsBoot3GuestRangeBounded(uint32_t ram_base, uint32_t ram_size,
	uint32_t address, uint32_t length)
{
	if (!length) return false;
	const uint64_t ram_end = (uint64_t)ram_base + ram_size;
	const uint64_t range_end = (uint64_t)address + length;
	return ram_end <= UINT64_C(0x100000000) &&
		address >= ram_base && range_end <= ram_end &&
		range_end <= UINT64_C(0x100000000);
}

struct NsBoot3TransactionReceipt {
	NsBoot3TransactionStage stage;
	/* A classic Handle value is the address of its master-pointer cell; that
	 * cell contains the movable data-body address. Keep the two identities
	 * separate so a returned Handle cannot be mistaken for executable bytes. */
	uint32_t boot2_base, request_sp, trap_result_slot;
	uint32_t master_pointer, data_body;
	uint32_t relocated_origin, boot3_pre_reloc_sp;
	NsBoot3PreexecBridgeStage bridge_stage;
	uint32_t bridge_copy_source, bridge_copy_destination, bridge_copy_length;
	uint32_t c5_request_sp, c5_result_slot, c5_handle, c5_body;
	bool c5_payload_candidate_seen;
	uint32_t c5_owned_target_sp, c5_payload_return_sp, c5_payload_d0;
	uint32_t c5_helper_sp, c5_caller_sp;
	NsBoot3TailGeneration tail_generation;
	uint32_t tail_origin, tail_direct_d0;
	uint32_t tail_copy_source, tail_copy_destination, tail_copy_length;
	uint32_t c8_pb;
	uint64_t rejects, prefetch_rejects, ownership_rejects, ambiguities;
	bool failed_closed;
	NsBoot3TransactionReceipt() : stage(NS_BOOT3_TX_IDLE), boot2_base(0),
		request_sp(0), trap_result_slot(0), master_pointer(0),
		data_body(0), relocated_origin(0), boot3_pre_reloc_sp(0),
		bridge_stage(NS_BOOT3_BRIDGE_IDLE), bridge_copy_source(0),
		bridge_copy_destination(0), bridge_copy_length(0),
		c5_request_sp(0), c5_result_slot(0),
		c5_handle(0), c5_body(0), c5_payload_candidate_seen(false), c5_owned_target_sp(0),
		c5_payload_return_sp(0), c5_payload_d0(0),
		c5_helper_sp(0), c5_caller_sp(0), tail_generation(NS_BOOT3_TAIL_UNSET),
		tail_origin(0), tail_direct_d0(0), tail_copy_source(0),
		tail_copy_destination(0), tail_copy_length(0), c8_pb(0), rejects(0),
		prefetch_rejects(0), ownership_rejects(0), ambiguities(0), failed_closed(false) {}
	bool advance(NsBoot3TransactionStage from, NsBoot3TransactionStage to) {
		if (stage != from) { ++rejects; return false; }
		stage = to; return true;
	}
	bool request(uint32_t base, uint32_t sp) {
		if (!base || !sp || failed_closed || !advance(NS_BOOT3_TX_IDLE, NS_BOOT3_TX_BOOT2_REQUEST)) return false;
		boot2_base = base; request_sp = sp; return true;
	}
	bool adopt_candidate(uint32_t base, uint32_t sp) {
		/* The candidate ladder has already authenticated the returned Handle and
		 * complete v02.28 extent.  Adoption records provenance only; it does not
		 * consume the Handle or manufacture the A-line result. */
		if (!base || !sp || failed_closed || stage != NS_BOOT3_TX_IDLE ||
		    bridge_stage != NS_BOOT3_BRIDGE_IDLE) { ++rejects; return false; }
		boot2_base = base; request_sp = sp; trap_result_slot = sp + 6u;
		stage = NS_BOOT3_TX_BOOT2_REQUEST;
		bridge_stage = NS_BOOT3_BRIDGE_ADOPTED;
		return true;
	}
	bool consume(uint32_t h, uint32_t m) {
		if (!h || !m || failed_closed || !advance(NS_BOOT3_TX_BOOT2_REQUEST, NS_BOOT3_TX_BOOT3_CONSUMED)) return false;
		master_pointer = h; data_body = m; return true;
	}
	bool relocate(uint32_t destination) {
		if (destination < 0xfau || failed_closed || !advance(NS_BOOT3_TX_BOOT3_CONSUMED, NS_BOOT3_TX_RELOCATION)) return false;
		relocated_origin = destination - 0xfau; return true;
	}
	bool c5(uint32_t observed_return, uint32_t expected_return) {
		if (failed_closed || observed_return != expected_return) { ++ownership_rejects; return false; }
		return advance(NS_BOOT3_TX_RELOCATION, NS_BOOT3_TX_C5_PTCH);
	}
	bool c5_request(uint32_t sp) {
		if (failed_closed || !sp) { ++ownership_rejects; failed_closed = true; return false; }
		if (stage == NS_BOOT3_TX_RELOCATION && c5_request_sp == sp) return false;
		if (stage != NS_BOOT3_TX_RELOCATION || c5_request_sp) {
			++ownership_rejects; failed_closed = true; return false;
		}
		c5_request_sp = sp; c5_result_slot = sp + 6u; return true;
	}
	bool c5_complete(uint32_t sp, uint32_t handle, uint32_t body) {
		if (failed_closed || !handle || !body) {
			++ownership_rejects; failed_closed = true; return false;
		}
		if (stage == NS_BOOT3_TX_C5_PTCH && c5_result_slot == sp &&
		    c5_handle == handle && c5_body == body) return false;
		if (stage != NS_BOOT3_TX_RELOCATION || sp != c5_result_slot ||
		    !c5_request_sp || c5_handle || c5_body) {
			++ownership_rejects; failed_closed = true; return false;
		}
		c5_handle = handle; c5_body = body;
		return advance(NS_BOOT3_TX_RELOCATION, NS_BOOT3_TX_C5_PTCH);
	}
	bool c5_payload_candidate(uint32_t body) {
		/* +0x2240 may be reported while its JSR is only fetched.  Keep that
		 * callback non-advancing; a later owned-target fetch proves the control
		 * trajectory, not instruction retirement or architectural register state. */
		if (stage == NS_BOOT3_TX_C5_PTCH && c5_payload_candidate_seen &&
		    c5_body == body) return false;
		if (failed_closed || stage != NS_BOOT3_TX_C5_PTCH ||
		    !body || body != c5_body || c5_payload_candidate_seen) {
			++ownership_rejects; failed_closed = true; return false;
		}
		c5_payload_candidate_seen = true;
		return true;
	}
	bool c5_owned_target_fetch(uint32_t sp, uint32_t body) {
		if (stage == NS_BOOT3_TX_C5_OWNED_TARGET_FETCH && c5_body == body &&
		    c5_owned_target_sp == sp) return false;
		if (failed_closed || stage != NS_BOOT3_TX_C5_PTCH || !sp ||
		    !body || body != c5_body || !c5_payload_candidate_seen ||
		    c5_owned_target_sp) {
			++ownership_rejects; failed_closed = true; return false;
		}
		c5_owned_target_sp = sp;
		return advance(NS_BOOT3_TX_C5_PTCH, NS_BOOT3_TX_C5_OWNED_TARGET_FETCH);
	}
	bool c5_payload_return(uint32_t sp, uint32_t d0) {
		if (stage == NS_BOOT3_TX_C5_PAYLOAD_RETURN && c5_payload_return_sp == sp &&
		    c5_payload_d0 == d0) return false;
		if (failed_closed || stage != NS_BOOT3_TX_C5_OWNED_TARGET_FETCH ||
		    !c5_owned_target_sp || !sp || c5_payload_return_sp) {
			++ownership_rejects; failed_closed = true; return false;
		}
		c5_payload_return_sp = sp; c5_payload_d0 = d0;
		return advance(NS_BOOT3_TX_C5_OWNED_TARGET_FETCH, NS_BOOT3_TX_C5_PAYLOAD_RETURN);
	}
	bool c5_helper_rts(uint32_t sp) {
		if (stage == NS_BOOT3_TX_C5_HELPER_RTS && c5_helper_sp == sp) return false;
		if (failed_closed || stage != NS_BOOT3_TX_C5_PAYLOAD_RETURN ||
		    !c5_owned_target_sp || !sp || c5_helper_sp) {
			++ownership_rejects; failed_closed = true; return false;
		}
		c5_helper_sp = sp;
		return advance(NS_BOOT3_TX_C5_PAYLOAD_RETURN, NS_BOOT3_TX_C5_HELPER_RTS);
	}
	bool c5_caller_continuation(uint32_t sp, uint32_t d0) {
		if (stage == NS_BOOT3_TX_C5_CALLER_CONT && c5_caller_sp == sp &&
		    c5_payload_d0 == d0) return false;
		if (failed_closed || stage != NS_BOOT3_TX_C5_HELPER_RTS ||
		    !c5_owned_target_sp || !sp ||
		    d0 != c5_payload_d0 || c5_caller_sp) {
			++ownership_rejects; failed_closed = true; return false;
		}
		c5_caller_sp = sp;
		return advance(NS_BOOT3_TX_C5_HELPER_RTS, NS_BOOT3_TX_C5_CALLER_CONT);
	}
	bool tail_direct(uint32_t origin, uint32_t d0) {
		if (stage == NS_BOOT3_TX_C5_CALLER_CONT &&
		    tail_generation == NS_BOOT3_TAIL_DIRECT_READY &&
		    relocated_origin == origin && tail_origin == origin &&
		    tail_direct_d0 == d0) return false;
		if (failed_closed || stage != NS_BOOT3_TX_C5_CALLER_CONT || !origin ||
		    origin != relocated_origin || !d0 ||
		    tail_generation != NS_BOOT3_TAIL_UNSET) {
			++ownership_rejects; failed_closed = true; return false;
		}
		tail_origin = origin; tail_direct_d0 = d0;
		tail_generation = NS_BOOT3_TAIL_DIRECT_READY;
		return true;
	}
	bool tail_copy_request(uint32_t origin, uint32_t d0, uint32_t source,
		uint32_t destination, uint32_t length, uint32_t ram_base,
		uint32_t ram_size) {
		if (stage == NS_BOOT3_TX_C5_CALLER_CONT &&
		    tail_generation == NS_BOOT3_TAIL_COPY_REQUEST &&
		    relocated_origin == origin && d0 == length &&
		    tail_copy_source == source && tail_copy_destination == destination &&
		    tail_copy_length == length) return false;
		uint32_t expected_source = 0, expected_end = 0;
		const bool coordinates = NsBoot3OffsetAddress(origin,
			NS_BOOT3_V0228_TAIL_ENTRY_OFFSET,&expected_source) &&
			NsBoot3OffsetAddress(origin,NS_BOOT3_V0228_TAIL_END_OFFSET,&expected_end);
		if (failed_closed || stage != NS_BOOT3_TX_C5_CALLER_CONT || !origin ||
		    origin != relocated_origin || tail_generation != NS_BOOT3_TAIL_UNSET ||
		    d0 != NS_BOOT3_V0228_TAIL_COPY_LENGTH || d0 != length ||
		    !coordinates || source != expected_source ||
		    (uint64_t)source + length != expected_end ||
		    !NsBoot3GuestRangeBounded(ram_base,ram_size,source,length) ||
		    !NsBoot3GuestRangeBounded(ram_base,ram_size,destination,length)) {
			++ownership_rejects; failed_closed = true; return false;
		}
		tail_copy_source = source; tail_copy_destination = destination;
		tail_copy_length = length;
		tail_generation = NS_BOOT3_TAIL_COPY_REQUEST;
		return true;
	}
	bool tail_copy_complete(uint32_t destination, uint32_t jump_target) {
		if (stage == NS_BOOT3_TX_C5_CALLER_CONT &&
		    tail_generation == NS_BOOT3_TAIL_COPY_READY &&
		    tail_copy_destination == destination && jump_target == destination &&
		    destination >= NS_BOOT3_V0228_TAIL_ENTRY_OFFSET &&
		    tail_origin == destination - NS_BOOT3_V0228_TAIL_ENTRY_OFFSET)
			return false;
		if (failed_closed || tail_generation != NS_BOOT3_TAIL_COPY_REQUEST ||
		    destination != tail_copy_destination || jump_target != destination ||
		    destination < NS_BOOT3_V0228_TAIL_ENTRY_OFFSET) {
			++ownership_rejects; failed_closed = true; return false;
		}
		tail_origin = destination - NS_BOOT3_V0228_TAIL_ENTRY_OFFSET;
		tail_generation = NS_BOOT3_TAIL_COPY_READY;
		return true;
	}
	bool tail_ready() const {
		return tail_generation == NS_BOOT3_TAIL_DIRECT_READY ||
			tail_generation == NS_BOOT3_TAIL_COPY_READY;
	}
	bool c8_getvol(uint32_t pb) {
		if (failed_closed || !pb) { ++ownership_rejects; failed_closed = true; return false; }
		if (stage == NS_BOOT3_TX_C8_GETVOL && c8_pb == pb) return false;
		if (stage != NS_BOOT3_TX_C5_CALLER_CONT || !tail_ready() || c8_pb) {
			++ownership_rejects; failed_closed = true; return false;
		}
		c8_pb = pb; return advance(NS_BOOT3_TX_C5_CALLER_CONT, NS_BOOT3_TX_C8_GETVOL);
	}
	bool c8_getvol() {
		if (failed_closed || !tail_ready()) {
			++ownership_rejects; failed_closed = true; return false;
		}
		return advance(NS_BOOT3_TX_C5_CALLER_CONT, NS_BOOT3_TX_C8_GETVOL);
	}
	bool c8_post() { return !failed_closed && advance(NS_BOOT3_TX_C8_GETVOL, NS_BOOT3_TX_C8_POST); }
	void ambiguous_request() { ++ambiguities; failed_closed = true; }
};

/* At ROM dispatcher r24=5000dfa2 the DR has pushed A2 after the 8-byte
 * exception frame. Thus caller SP is current A7+12, not +8. */
static inline bool NsBoot3AlineFrame(uint32_t dispatcher_sp,
	uint32_t *caller_sp, uint32_t *fault_pc_slot)
{
	if (dispatcher_sp > 0xfffffff3u) return false;
	if (caller_sp) *caller_sp = dispatcher_sp + 12u;
	if (fault_pc_slot) *fault_pc_slot = dispatcher_sp + 6u;
	return true;
}

struct NsBoot3C8Receipt {
	bool pb_valid, getvol_seen, post_seen;
	uint32_t pb, d0;
	uint16_t bootdrive_pre, io_vref, bootdrive_post;
	NsBoot3C8Receipt() : pb_valid(false), getvol_seen(false), post_seen(false),
		pb(0), d0(0), bootdrive_pre(0), io_vref(0), bootdrive_post(0) {}
	bool semantic() const {
		return pb_valid && getvol_seen && post_seen && (uint16_t)d0 == 0 &&
			bootdrive_post == io_vref;
	}
	bool acceptance_transition() const {
		return semantic() && bootdrive_pre == 0x0008u &&
			io_vref == 0x8023u && bootdrive_post == 0x8023u;
	}
};

static inline const char *NsBoot3TransactionStageName(NsBoot3TransactionStage s)
{
	static const char *const names[] = {"IDLE","BOOT2-REQUEST","BOOT3-CONSUMED",
		"RELOCATION","C5-PTCH","C5-OWNED-TARGET-FETCH","C5-PAYLOAD-RETURN",
		"C5-HELPER-RTS","C5-CALLER-CONT","C8-GETVOL","C8-POST"};
	return (unsigned)s < sizeof(names)/sizeof(names[0]) ? names[(unsigned)s] : "INVALID";
}

#endif
