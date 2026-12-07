#include "boot3_transaction_receipt.h"
#include <assert.h>

int main()
{
	assert(NsBoot3A81fExact(NsBoot3A81fMask(true,true,true,true,true,true,true,true)));
	for (unsigned bit = 0; bit < 8; ++bit)
		assert(!NsBoot3A81fExact(NS_BOOT3_A81F_ALL & ~(1u << bit)));
	uint32_t caller = 0, fault_slot = 0;
	assert(NsBoot3AlineFrame(0x1000u, &caller, &fault_slot));
	assert(caller == 0x100cu && fault_slot == 0x1006u);
	assert(!NsBoot3AlineFrame(0xfffffff4u, &caller, &fault_slot));
	NsBoot3TransactionReceipt r;
	assert(r.request(0x1000, 0x8000));
	assert(r.consume(0x2000, 0x3000));
	r.boot3_pre_reloc_sp = 0xe60eu;
	assert(r.master_pointer == 0x2000 && r.data_body == 0x3000);
	NsBoot3TransactionReceipt wrong_owner;
	assert(!wrong_owner.consume(0x2000, 0x3000));
	assert(wrong_owner.rejects == 1);
	assert(r.relocate(0x50fa));
	assert(r.relocated_origin == 0x5000);
	assert(!r.c5(0x6fb0, 0x6fc0));
	assert(r.c5(0x6fc0, 0x6fc0));
	assert(r.stage == NS_BOOT3_TX_C5_PTCH);
	NsBoot3TransactionReceipt ambiguous;
	assert(ambiguous.request(0x1000, 0x8000));
	ambiguous.ambiguous_request();
	assert(ambiguous.failed_closed && ambiguous.ambiguities == 1);
	assert(!ambiguous.consume(0x2000, 0x3000));
	NsCandidateSystemLoaderReceipt loader;
	/* +0x8a is a block-entry liveness callback, not retired execution. A
	 * duplicate therefore has no transaction effect, while a distinct tuple is kept. */
	loader.entry_liveness_seen(0x1000, 0x2000, 7, 0x68060000);
	loader.entry_liveness_seen(0x1000, 0x2000, 7, 0x68060000);
	assert(loader.stage == NS_CSL_IDLE && !loader.failed_closed && loader.ambiguities == 0);
	assert(loader.entry_liveness_total == 2 && loader.entry_liveness_count == 1);
	loader.entry_liveness_seen(0x1000, 0x2004, 7, 0x68060004);
	assert(loader.entry_liveness_count == 2 && loader.entry_liveness[1].a7 == 0x2004);
	NsCandidateSystemLoaderReceipt bounded_liveness;
	for (uint32_t i = 0; i < 9; ++i)
		bounded_liveness.entry_liveness_seen(0x1000 + i, 0x2000, 7, 0x68060000);
	assert(bounded_liveness.entry_liveness_total == 9 &&
		bounded_liveness.entry_liveness_count == 8 &&
		bounded_liveness.entry_liveness_dropped == 1);
	static const uint16_t preexec_offsets[] = {
		0x08a,0x0d6,0x0bc,0x0c0,0x0d2,0x0fa,0x104,0x106,
		0x110,0x112,0x120,0x122,0x126,0x128,0x12c,0x12e,
		0x136,0x138,0x142,0x144,0x150,0x15c,0x15e,0x160,
		0x162,0x164,0x166,0x176,0x178,0x17a,0x17e,0x180,
		0x186,0x18a,0x18e
	};
	for (unsigned i = 0; i < NS_CSL_PREEXEC_LANDMARKS; ++i) {
		assert(NsCandidateLoaderPreexecLandmarkOffset(i) == preexec_offsets[i]);
		assert(NsCandidateLoaderPreexecLandmarkIndex(preexec_offsets[i]) == (int)i);
	}
	assert(NsCandidateLoaderPreexecLandmarkIndex(0x08b) == -1);
	NsCandidateSystemLoaderReceipt trail;
	trail.preexec_seen(0, 0x68060000, 0x2000, 0, 1, 6, 7, 0xa0, 0xa4);
	trail.preexec_seen(0, 0x68060004, 0x2004, 2, 3, 8, 9, 0xb0, 0xb4);
	trail.preexec_callback_gap();
	trail.preexec_seen(0, 0x68060006, 0x2006, 3, 4, 9, 10, 0xb8, 0xbc);
	trail.preexec_seen(1, 0x68060008, 0x2008, 4, 5, 10, 11, 0xc0, 0xc4);
	assert(trail.stage == NS_CSL_IDLE && !trail.failed_closed);
	assert(trail.preexec_observed == 3 && trail.preexec_consecutive_dedup == 1);
	assert(trail.preexec_count == 3 && trail.preexec[0].seq == 1 &&
		trail.preexec[0].offset == 0x08a && trail.preexec[0].d7 == 7 &&
		trail.preexec[1].seq == 2 && trail.preexec[1].offset == 0x08a &&
		trail.preexec[2].seq == 3 && trail.preexec[2].offset == 0x0d6);
	assert(trail.preexec_landmark_hits[0] == 2 && trail.preexec_landmark_hits[1] == 1 &&
		trail.preexec_last_offset_valid && trail.preexec_last_offset == 0x0d6);
	NsCandidateSystemLoaderReceipt capped_trail;
	for (unsigned i = 0; i < NS_CSL_PREEXEC_RECORDS + 1u; ++i)
		capped_trail.preexec_seen(i % NS_CSL_PREEXEC_LANDMARKS, 0x68060000 + i,
			0, 0, 0, 0, 0, 0, 0);
	assert(capped_trail.preexec_observed == NS_CSL_PREEXEC_RECORDS + 1u &&
		capped_trail.preexec_count == NS_CSL_PREEXEC_RECORDS &&
		capped_trail.preexec_dropped == 1 && capped_trail.preexec[31].seq == 32);
	/* Exact preexec A995, not +0x8a, roots the transaction. Its exact
	 * callback tuple deduplicates; a different tuple is nested ambiguity. */
	assert(loader.root_initres(0x1000, 0x1164, 0x1234));
	assert(loader.stage == NS_CSL_INITRES_REQUEST && loader.preexec_roots == 1);
	assert(!loader.root_initres(0x1000, 0x1164, 0x1234));
	assert(!loader.failed_closed && loader.canonical_dedup == 1);
	NsCandidateSystemLoaderReceipt malformed_root;
	assert(!malformed_root.root_initres(0x1000, 0x1166, 0x1234));
	assert(malformed_root.stage == NS_CSL_IDLE && malformed_root.rejects == 1);
	NsCandidateSystemLoaderReceipt nested_root;
	assert(nested_root.root_initres(0x1000, 0x1164, 0x1234));
	assert(!nested_root.root_initres(0x1004, 0x1168, 0x1234));
	assert(nested_root.failed_closed && nested_root.ambiguities == 1);
	assert(NsCandidateA7Owns(loader.initres_result_slot,0x1234));
	assert(!NsCandidateA7Owns(loader.initres_result_slot,0x1236));
	assert(loader.step(NS_CSL_INITRES_REQUEST, NS_CSL_INITRES_COMPLETE));
	assert(loader.step(NS_CSL_INITRES_COMPLETE, NS_CSL_BOOT2_REQUEST));
	loader.boot2_request_slot = 0x1ffa;
	assert(NsCandidateResultA7Owns(loader.boot2_request_slot, 0x2000));
	assert(!NsCandidateResultA7Owns(loader.boot2_request_slot, 0x1ffe));
	NsCandidateSystemLoaderReceipt continuation_mismatch;
	assert(continuation_mismatch.root_initres(0x1000, 0x1164, 0x1234));
	if (!NsCandidateA7Owns(continuation_mismatch.initres_result_slot, 0x1236))
		continuation_mismatch.refuse();
	assert(continuation_mismatch.failed_closed && continuation_mismatch.rejects == 1);
	loader.boot2_result_slot = 0x2000;
	assert(loader.step(NS_CSL_BOOT2_REQUEST, NS_CSL_BOOT2_COMPLETE));
	loader.boot2_consume_slot = 0x2100;
	assert(loader.step(NS_CSL_BOOT2_COMPLETE, NS_CSL_BOOT2_A025_REQUEST));
	assert(loader.step(NS_CSL_BOOT2_A025_REQUEST, NS_CSL_BOOT2_CONSUMED));
	assert(loader.step(NS_CSL_BOOT2_CONSUMED, NS_CSL_BOOT2_RELOC_REQUEST));
	assert(loader.step(NS_CSL_BOOT2_RELOC_REQUEST, NS_CSL_BOOT2_RELOC_COMPLETE));
	loader.a998_arg_slot = 0x2200;
	loader.boot2_refnum = 11; /* A stack-selected non-System map is valid. */
	assert(loader.step(NS_CSL_BOOT2_RELOC_COMPLETE, NS_CSL_BOOT2_MAP_REQUEST));
	assert(NsCandidatePostWordA7Owns(loader.a998_arg_slot,0x2202));
	assert(!NsCandidatePostWordA7Owns(loader.a998_arg_slot,0x2200));
	assert(loader.step(NS_CSL_BOOT2_MAP_REQUEST, NS_CSL_BOOT2_REFNUM));
	assert(loader.step(NS_CSL_BOOT2_REFNUM, NS_CSL_BOOT3_REQUEST));
	loader.boot3_request_slot = 0x2300;
	assert(NsCandidateResultA7Owns(loader.boot3_request_slot, 0x2306));
	assert(loader.step(NS_CSL_BOOT3_REQUEST, NS_CSL_BOOT3_COMPLETE));
	loader.ambiguous();
	assert(loader.failed_closed && !loader.step(NS_CSL_BOOT3_COMPLETE, NS_CSL_IDLE));
	assert(NsCandidateOwnedHandle(0x2000,0x2000,0x3000,0x3000));
	assert(!NsCandidateOwnedHandle(0x2000,0x2004,0x3000,0x3000));
	assert(!NsCandidateOwnedHandle(0x2000,0x2000,0x3000,0x3004));
	assert(NsCandidateA0A3OwnHandle(0x2000,0x2000,0x2000,0x3000,0x3000));
	assert(!NsCandidateA0A3OwnHandle(0x2000,0x2000,0x3000,0x3000,0x3000));
	assert(!NsCandidateA0A3OwnHandle(0x2000,0x2000,0x2000,0x3000,0x3004));
	assert(NsCandidateWholeHashOwnedHandle(0x2000,0x3000,1946,0x84a279ec,0x84a279ec));
	assert(!NsCandidateWholeHashOwnedHandle(0,0x3000,1946,0x84a279ec,0x84a279ec));
	assert(!NsCandidateWholeHashOwnedHandle(0x2000,0x3000,0,0x84a279ec,0x84a279ec));
	assert(!NsCandidateWholeHashOwnedHandle(0x2000,0x3000,1946,0x84a279ed,0x84a279ec));
	assert(NsCandidateResultSlotPointerChain(0x1000,0x2000,0x3000,1946,
		0x84a279ec,0x84a279ec));
	assert(!NsCandidateResultSlotPointerChain(0,0x2000,0x3000,1946,
		0x84a279ec,0x84a279ec));
	/* Raw returned-chain rows are exit-only evidence. The mask is ordered so a
	 * bad pointer reports the first unsafe dereference without normalizing it. */
	assert(NsCandidateRawReturnedChainFirstFailure(0) == NS_CSL_RAW_SLOT_OOB);
	assert(NsCandidateRawReturnedChainFirstFailure(NS_CSL_RAW_SLOT_BOUNDED) ==
		NS_CSL_RAW_NIL_HANDLE);
	assert(NsCandidateRawReturnedChainFirstFailure(NS_CSL_RAW_SLOT_BOUNDED |
		NS_CSL_RAW_HANDLE_NONNIL) == NS_CSL_RAW_HANDLE_OOB);
	assert(NsCandidateRawReturnedChainFirstFailure(NS_CSL_RAW_SLOT_BOUNDED |
		NS_CSL_RAW_HANDLE_NONNIL | NS_CSL_RAW_HANDLE_CELL_BOUNDED) ==
		NS_CSL_RAW_NIL_BODY);
	assert(NsCandidateRawReturnedChainFirstFailure(NS_CSL_RAW_SLOT_BOUNDED |
		NS_CSL_RAW_HANDLE_NONNIL | NS_CSL_RAW_HANDLE_CELL_BOUNDED |
		NS_CSL_RAW_BODY_NONNIL) == NS_CSL_RAW_BODY_OOB);
	assert(NsCandidateRawReturnedChainFirstFailure(NS_CSL_RAW_ALL &
		~NS_CSL_RAW_HASH_MATCH) == NS_CSL_RAW_HASH_MISMATCH);
	assert(NsCandidateRawReturnedChainFirstFailure(NS_CSL_RAW_ALL) == NS_CSL_RAW_PASS);
	assert(!NsCandidateRawReturnedChainExtentBounded(0x1000, 0x1000, 0x0fffu, 1));
	assert(NsCandidateRawReturnedChainExtentBounded(0x1000, 0x1000, 0x1ff0, 16));
	assert(!NsCandidateRawReturnedChainExtentBounded(0xfffffff0u, 0x20u,
		0xfffffff8u, 16));
	static const uint8_t owned_bytes[] = {
		0x20,0x4b,0xa0,0x29,0x2f,0x0b,0xa9,0x92,0x2f,0x0b,
		0x20,0x78,0x02,0xae,0xd1,0xfc,0x11,0x22,0x33,0x44
	};
	uint32_t owned_hash = 0;
	uint8_t owned_prefix[16] = {}, owned_suffix[16] = {};
	unsigned owned_prefix_count = 0, owned_suffix_count = 0;
	assert(NsCandidateOwnedExtentFingerprint(owned_bytes, sizeof(owned_bytes),
		&owned_hash, owned_prefix, &owned_prefix_count, owned_suffix,
		&owned_suffix_count));
	assert(owned_hash == 0xfad22f65u);
	assert(owned_hash == NsCandidateOwnedExtentFnv1a(owned_bytes, sizeof(owned_bytes)));
	assert(owned_prefix_count == 16 && owned_suffix_count == 16);
	assert(owned_prefix[0] == 0x20 && owned_prefix[15] == 0xfc);
	assert(owned_suffix[0] == 0x2f && owned_suffix[15] == 0x44);
	uint8_t short_prefix[16] = {}, short_suffix[16] = {};
	assert(NsCandidateOwnedExtentFingerprint(owned_bytes, 3, &owned_hash,
		short_prefix, &owned_prefix_count, short_suffix, &owned_suffix_count));
	assert(owned_prefix_count == 3 && owned_suffix_count == 3 &&
		short_prefix[2] == 0xa0 && short_suffix[0] == 0x20);
	assert(!NsCandidateOwnedExtentFingerprint(0, sizeof(owned_bytes), &owned_hash,
		owned_prefix, &owned_prefix_count, owned_suffix, &owned_suffix_count));
	assert(!NsCandidateOwnedExtentFingerprint(owned_bytes, 0, &owned_hash,
		owned_prefix, &owned_prefix_count, owned_suffix, &owned_suffix_count));
	assert(!NsCandidateOwnedExtentFingerprint(owned_bytes,
		NS_CSL_OWNED_EXTENT_DIAGNOSTIC_CAP + 1u, &owned_hash, owned_prefix,
		&owned_prefix_count, owned_suffix, &owned_suffix_count));
	NsCandidateRawReturnedChainRow raw;
	raw.phase = NS_CSL_RAW_RETURN_BOOT2; raw.base = 0x1000; raw.pc = 0x1178;
	raw.result_slot = 0x2000;
	raw.raw_handle = 0x3000; raw.raw_body = 0x4000;
	raw.raw_handle_valid = raw.raw_body_valid = raw.observed_hash_valid = true;
	raw.ram_base = 0; raw.ram_size = 0x10000; raw.expected_size = 1946;
	raw.observed_hash = raw.expected_hash = 0x84a279ecu;
	raw.mask = NS_CSL_RAW_ALL; raw.first_failure = NS_CSL_RAW_PASS;
	raw.raw_body_bytes_count = 16; raw.raw_body_bytes[0] = 0x4e;
	assert(NsCandidateRawReturnedChainPass(raw));
	assert(!NsCandidateRawReturnedChainAuthenticatedExtent(raw));
	raw.extent_checked = raw.extent_valid = raw.raw_header_valid = true;
	raw.extent_result = 0; raw.raw_mp12 = 0xaba00004u;
	raw.raw_mp8 = raw.owned_size = sizeof(owned_bytes); raw.raw_mp4 = 0x3000;
	raw.owned_hash = NsCandidateOwnedExtentFnv1a(owned_bytes, sizeof(owned_bytes));
	raw.owned_hash_valid = true; raw.owned_prefix_count = raw.owned_suffix_count = 16;
	assert(NsCandidateRawReturnedChainAuthenticatedExtent(raw));
	assert(NsCandidateAuthenticatedExtentMatches(raw, sizeof(owned_bytes), 0xfad22f65u));
	assert(!NsCandidateAuthenticatedExtentMatches(raw, sizeof(owned_bytes) + 1u, 0xfad22f65u));
	assert(!NsCandidateAuthenticatedExtentMatches(raw, sizeof(owned_bytes), 0xfad22f64u));
	raw.owned_size = NS_CSL_OWNED_EXTENT_DIAGNOSTIC_CAP + 1u;
	assert(!NsCandidateRawReturnedChainAuthenticatedExtent(raw));
	raw.owned_size = sizeof(owned_bytes);
	NsCandidateRawReturnedChainReceipt raw_receipt;
	assert(raw_receipt.record(raw) == NS_CSL_RAW_RECORD_NEW);
	assert(raw_receipt.record(raw) == NS_CSL_RAW_RECORD_DEDUP);
	assert(raw_receipt.total == 2 && raw_receipt.count == 1 && raw_receipt.dedup == 1 &&
		raw_receipt.rows[0].raw_body_bytes_count == 16 &&
		raw_receipt.rows[0].raw_body_bytes[0] == 0x4e);
	NsCandidateRawReturnedChainRow raw_hash_mismatch = raw;
	raw_hash_mismatch.mask &= ~NS_CSL_RAW_HASH_MATCH;
	raw_hash_mismatch.first_failure = NS_CSL_RAW_HASH_MISMATCH;
	raw_hash_mismatch.observed_hash = 0x11111111u;
	NsCandidateRawReturnedChainReceipt hash_receipt;
	assert(hash_receipt.record(raw_hash_mismatch) == NS_CSL_RAW_RECORD_NEW);
	raw_hash_mismatch.observed_hash = 0x22222222u;
	assert(hash_receipt.record(raw_hash_mismatch) == NS_CSL_RAW_RECORD_NEW);
	assert(hash_receipt.count == 2 && hash_receipt.dedup == 0);
	NsCandidateRawReturnedChainRow raw_changed = raw;
	raw_changed.raw_body = 0x5000;
	assert(raw_receipt.record(raw_changed) == NS_CSL_RAW_RECORD_NEW);
	assert(raw_receipt.count == 2);
	NsCandidateRawReturnedChainRow raw_changed_origin = raw;
	raw_changed_origin.base = raw.base + 2u;
	assert(raw_receipt.record(raw_changed_origin) == NS_CSL_RAW_RECORD_NEW);
	NsCandidateRawReturnedChainRow raw_changed_pc = raw;
	raw_changed_pc.pc = raw.pc + 2u;
	assert(raw_receipt.record(raw_changed_pc) == NS_CSL_RAW_RECORD_NEW);
	assert(NsCandidateRawReturnedChainSameContinuation(raw, raw));
	assert(!NsCandidateRawReturnedChainSameContinuation(raw, raw_changed));
	NsCandidateSystemLoaderReceipt completed_duplicate;
	completed_duplicate.completed_return_record(raw);
	assert(completed_duplicate.completed_return_seen(raw));
	assert(!completed_duplicate.failed_closed && completed_duplicate.continuation_dedup == 1);
	NsCandidateRawReturnedChainRow changed_continuation = raw;
	changed_continuation.pc = 0x117a;
	assert(!completed_duplicate.completed_return_seen(changed_continuation));
	assert(completed_duplicate.failed_closed && completed_duplicate.ambiguities == 1);
	NsCandidateRawReturnedChainReceipt raw_cap;
	for (uint32_t i = 0; i < 9; ++i) {
		NsCandidateRawReturnedChainRow row = raw;
		row.result_slot += i * 4u;
		assert(raw_cap.record(row) == (i < 8 ? NS_CSL_RAW_RECORD_NEW :
			NS_CSL_RAW_RECORD_DROPPED));
	}
	assert(raw_cap.total == 9 && raw_cap.count == 8 && raw_cap.dropped == 1);
	static const NsCandidateInFlightRequest request_shapes[] = {
		NS_CSL_REQUEST_BOOT1_A9A0, NS_CSL_REQUEST_BOOT2_A025,
		NS_CSL_REQUEST_BOOT2_A998, NS_CSL_REQUEST_BOOT2_A81F
	};
	for (unsigned i = 0; i < sizeof(request_shapes)/sizeof(request_shapes[0]); ++i) {
		NsCandidateSystemLoaderReceipt same_request;
		assert(same_request.begin_in_flight_request(request_shapes[i], 0x1000, 0x2000, 2, 3));
		assert(!same_request.begin_in_flight_request(request_shapes[i], 0x1000, 0x2000, 2, 3));
		assert(!same_request.failed_closed && same_request.in_flight_dedup == 1);
		assert(same_request.finish_in_flight_request(request_shapes[i]));
		NsCandidateSystemLoaderReceipt nested_request;
		assert(nested_request.begin_in_flight_request(request_shapes[i], 0x1000, 0x2000, 2, 3));
		assert(!nested_request.begin_in_flight_request(request_shapes[i], 0x1000, 0x2004, 2, 3));
		assert(nested_request.failed_closed && nested_request.ambiguities == 1);
	}
	NsCandidateSystemLoaderReceipt optional_dispatcher;
	optional_dispatcher.dispatcher_a995_seen(0x1000, 0x1164, 0x1234);
	optional_dispatcher.dispatcher_a81f_seen(0x1000, 0x25fe, 0x2300);
	assert(optional_dispatcher.stage == NS_CSL_IDLE && !optional_dispatcher.failed_closed);
	assert(optional_dispatcher.root_initres(0x1000, 0x1164, 0x1234));
	optional_dispatcher.dispatcher_a995_seen(0x1000, 0x1164, 0x1236);
	optional_dispatcher.dispatcher_a995_seen(0x1000, 0x1164, 0x1234);
	optional_dispatcher.boot2_body = 0x2000;
	optional_dispatcher.boot2_relocated_origin = 0x3000;
	optional_dispatcher.boot3_request_slot = 0x2300;
	optional_dispatcher.stage = NS_CSL_BOOT3_REQUEST;
	optional_dispatcher.dispatcher_a81f_seen(0x2000, 0x25fe, 0x2300);
	optional_dispatcher.dispatcher_a81f_seen(0x3000, 0x35fe, 0x2302);
	optional_dispatcher.dispatcher_a81f_seen(0x3000, 0x35fe, 0x2300);
	assert(optional_dispatcher.dispatcher_a995_corroborated == 1 &&
		optional_dispatcher.dispatcher_a81f_corroborated == 1);
	assert(NsCandidateRelocatedCopyOwned(0x3000, 0x3018, 0x782,
		0x12345678, 0x12345678));
	assert(!NsCandidateRelocatedCopyOwned(0x3000, 0x301a, 0x782,
		0x12345678, 0x12345678));
	assert(!NsCandidateRelocatedCopyOwned(0x3000, 0x3018, 0x780,
		0x12345678, 0x12345678));
	assert(!NsCandidateRelocatedCopyOwned(0x3000, 0x3018, 0x782,
		0x12345678, 0x87654321));
	/* The A998 stack argument may select an Enabler/other map.  Ownership is
	 * its exact slot plus CurMap equality, not equality with InitResources. */
	loader.initres_refnum = 7; loader.boot2_refnum = 11;
	assert(loader.initres_refnum != loader.boot2_refnum);
	/* The master pointer owns the map even when Memory Manager compaction moves
	 * its body; current-body bounds are checked by the map snapshot caller. */
	assert(NsCandidateSameSysMapHandle(0x300,0x300));
	assert(!NsCandidateSameSysMapHandle(0x300,0x304));
	assert(!NsCandidateSameSysMapHandle(0,0));
	NsCandidateSystemLoaderReceipt negative;
	negative.refuse();
	assert(negative.failed_closed && negative.rejects == 1);
	NsCandidateSystemLoaderReceipt wrong_post_a7;
	wrong_post_a7.stage = NS_CSL_BOOT2_MAP_REQUEST;
	wrong_post_a7.a998_arg_slot = 0x2200;
	if (!NsCandidatePostWordA7Owns(wrong_post_a7.a998_arg_slot,0x2200))
		wrong_post_a7.refuse();
	assert(wrong_post_a7.failed_closed && wrong_post_a7.rejects == 1);
	assert(NsCandidateMapIdentity(0,0x10000,0x100,0x200,0x300,0x400));
	assert(!NsCandidateMapIdentity(0,0x10000,0x10000,0x200,0x300,0x400));
	NsBoot3C8Receipt c8;
	assert(!c8.semantic());
	c8.pb_valid = c8.getvol_seen = c8.post_seen = true;
	c8.io_vref = 0xfffdu; c8.bootdrive_post = 0xfffcu;
	assert(!c8.semantic());
	c8.bootdrive_post = c8.io_vref;
	assert(c8.semantic());
	assert(!c8.acceptance_transition());
	c8.bootdrive_pre = 0x0008u; c8.io_vref = c8.bootdrive_post = 0x8023u;
	assert(c8.acceptance_transition());
	c8.d0 = 0xffffffa5u;
	assert(!c8.semantic() && !c8.acceptance_transition());
	r.prefetch_rejects++;
	assert(r.prefetch_rejects == 1);
	NsBoot3TransactionReceipt bridge;
	assert(NS_BOOT3_V0228_RESOURCE_LENGTH == 0xd708u);
	assert(NS_BOOT3_V0228_COPY_LENGTH == 0xd60eu);
	assert(bridge.adopt_candidate(0x3000u, 0x4000u));
	assert(bridge.stage == NS_BOOT3_TX_BOOT2_REQUEST &&
		bridge.bridge_stage == NS_BOOT3_BRIDGE_ADOPTED &&
		bridge.trap_result_slot == 0x4006u);
	assert(!bridge.adopt_candidate(0x3000u, 0x4000u));
	NsBoot3TransactionReceipt tail;
	assert(tail.request(0x1000u,0x2000u));
	assert(tail.consume(0x3000u,0x4000u));
	assert(tail.relocate(0x50fau));
	assert(tail.c5_request(0x6000u));
	assert(!tail.c5_request(0x6000u) && !tail.failed_closed);
	assert(tail.c5_complete(0x6006u,0x7000u,0x8000u));
	assert(!tail.c5_complete(0x6006u,0x7000u,0x8000u) && !tail.failed_closed);
	assert(tail.c5_payload_candidate(0x8000u));
	assert(!tail.c5_payload_candidate(0x8000u) && !tail.failed_closed);
	assert(tail.stage == NS_BOOT3_TX_C5_PTCH);
	assert(tail.c5_owned_target_fetch(0x5ff2u,0x8000u));
	assert(!tail.c5_owned_target_fetch(0x5ff2u,0x8000u) && !tail.failed_closed);
	assert(tail.c5_payload_return(0x5feeu,0x12345678u));
	assert(!tail.c5_payload_return(0x5feeu,0x12345678u) && !tail.failed_closed);
	assert(tail.c5_helper_rts(0x6006u));
	assert(!tail.c5_helper_rts(0x6006u) && !tail.failed_closed);
	assert(tail.c5_caller_continuation(0x600au,0x12345678u));
	assert(!tail.c5_caller_continuation(0x600au,0x12345678u) && !tail.failed_closed);
	assert(tail.tail_direct(0x5000u,1u));
	assert(!tail.tail_direct(0x5000u,1u) && !tail.failed_closed);
	assert(tail.c8_getvol(0x9000u));
	assert(!tail.c8_getvol(0x9000u) && !tail.failed_closed);
	assert(tail.c8_post());
	NsBoot3TransactionReceipt changed;
	assert(changed.request(0x1000u,0x2000u)); assert(changed.consume(0x3000u,0x4000u));
	assert(changed.relocate(0x50fau)); assert(changed.c5_request(0x6000u));
	assert(!changed.c5_request(0x6002u) && changed.failed_closed);
	NsBoot3TransactionReceipt changed_candidate;
	assert(changed_candidate.request(0x1000u,0x2000u));
	assert(changed_candidate.consume(0x3000u,0x4000u));
	assert(changed_candidate.relocate(0x50fau));
	assert(changed_candidate.c5_request(0x6000u));
	assert(changed_candidate.c5_complete(0x6006u,0x7000u,0x8000u));
	assert(changed_candidate.c5_payload_candidate(0x8000u));
	assert(!changed_candidate.c5_payload_candidate(0x8002u) &&
		changed_candidate.failed_closed);
	NsBoot3TransactionReceipt changed_entry;
	assert(changed_entry.request(0x1000u,0x2000u));
	assert(changed_entry.consume(0x3000u,0x4000u));
	assert(changed_entry.relocate(0x50fau)); assert(changed_entry.c5_request(0x6000u));
	assert(changed_entry.c5_complete(0x6006u,0x7000u,0x8000u));
	assert(changed_entry.c5_payload_candidate(0x8000u));
	assert(changed_entry.c5_owned_target_fetch(0x5ff2u,0x8000u));
	assert(!changed_entry.c5_owned_target_fetch(0x5ff0u,0x8000u) && changed_entry.failed_closed);
	NsBoot3TransactionReceipt changed_return = tail;
	changed_return.stage = NS_BOOT3_TX_C5_OWNED_TARGET_FETCH;
	changed_return.failed_closed = false;
	changed_return.c5_payload_return_sp = 0;
	assert(changed_return.c5_payload_return(0x5feeu,0x12345678u));
	assert(!changed_return.c5_payload_return(0x5feeu,0x12345679u) &&
		changed_return.failed_closed);
	NsBoot3TransactionReceipt changed_rts = tail;
	changed_rts.stage = NS_BOOT3_TX_C5_PAYLOAD_RETURN;
	changed_rts.failed_closed = false;
	changed_rts.c5_helper_sp = 0;
	assert(!changed_rts.c5_helper_rts(0) && changed_rts.failed_closed);
	NsBoot3TransactionReceipt changed_cont = tail;
	changed_cont.stage = NS_BOOT3_TX_C5_HELPER_RTS;
	changed_cont.failed_closed = false;
	changed_cont.c5_caller_sp = 0;
	assert(!changed_cont.c5_caller_continuation(0x600au,0x12345679u) &&
		changed_cont.failed_closed);
	assert(NS_BOOT3_V0228_TAIL_END_OFFSET - NS_BOOT3_V0228_TAIL_ENTRY_OFFSET ==
		NS_BOOT3_V0228_TAIL_COPY_LENGTH);
	uint32_t address = 0;
	assert(NsBoot3OffsetAddress(0x1000u,0x856u,&address) && address == 0x1856u);
	assert(!NsBoot3OffsetAddress(0xfffff800u,0x856u,&address));
	assert(NsBoot3GuestRangeBounded(0,0x10000u,0xf000u,0x1000u));
	assert(!NsBoot3GuestRangeBounded(0,0x10000u,0xf000u,0x1001u));
	assert(NsBoot3GuestRangeBounded(0x1000u,0xfffff000u,0xfffff000u,0x1000u));
	assert(!NsBoot3GuestRangeBounded(0x1001u,0xffffffffu,0xfffff000u,0x1000u));
	assert(!NsBoot3GuestRangeBounded(0,0x10000u,0x1000u,0));
	auto c5_ready = []() {
		NsBoot3TransactionReceipt tx;
		assert(tx.request(0x1000u,0x2000u)); assert(tx.consume(0x3000u,0x4000u));
		assert(tx.relocate(0x50fau)); assert(tx.c5_request(0x6000u));
		assert(tx.c5_complete(0x6006u,0x7000u,0x8000u));
		assert(tx.c5_payload_candidate(0x8000u));
		assert(tx.c5_owned_target_fetch(0x5ff2u,0x8000u));
		assert(tx.c5_payload_return(0x5feeu,0)); assert(tx.c5_helper_rts(0x6006u));
		assert(tx.c5_caller_continuation(0x600au,0));
		return tx;
	};
	NsBoot3TransactionReceipt before_ready = c5_ready();
	assert(!before_ready.c8_getvol(0x9000u) && before_ready.failed_closed);
	NsBoot3TransactionReceipt direct_changed = c5_ready();
	assert(direct_changed.tail_direct(0x5000u,1u));
	assert(!direct_changed.tail_direct(0x5000u,2u) && direct_changed.failed_closed);
	NsBoot3TransactionReceipt copy = c5_ready();
	assert(copy.tail_copy_request(0x5000u,0xceb2u,0x5856u,0x20000u,0xceb2u,
		0,0x100000u));
	assert(!copy.tail_ready() && copy.relocated_origin == 0x5000u);
	assert(!copy.tail_copy_request(0x5000u,0xceb2u,0x5856u,0x20000u,0xceb2u,
		0,0x100000u) && !copy.failed_closed);
	assert(copy.tail_copy_complete(0x20000u,0x20000u));
	assert(copy.tail_ready() && copy.tail_origin == 0x1f7aau &&
		copy.relocated_origin == 0x5000u);
	assert(!copy.tail_copy_complete(0x20000u,0x20000u) && !copy.failed_closed);
	assert(copy.c8_getvol(0x9000u));
	NsBoot3TransactionReceipt copy_changed = c5_ready();
	assert(copy_changed.tail_copy_request(0x5000u,0xceb2u,0x5856u,0x20000u,
		0xceb2u,0,0x100000u));
	assert(!copy_changed.tail_copy_request(0x5000u,0xceb2u,0x5856u,0x21000u,
		0xceb2u,0,0x100000u) && copy_changed.failed_closed);
	NsBoot3TransactionReceipt no_request = c5_ready();
	assert(!no_request.tail_copy_complete(0x20000u,0x20000u) && no_request.failed_closed);
	NsBoot3TransactionReceipt changed_complete = c5_ready();
	assert(changed_complete.tail_copy_request(0x5000u,0xceb2u,0x5856u,0x20000u,
		0xceb2u,0,0x100000u));
	assert(!changed_complete.tail_copy_complete(0x20000u,0x20002u) &&
		changed_complete.failed_closed);
	NsBoot3TransactionReceipt direct_after_copy = c5_ready();
	assert(direct_after_copy.tail_copy_request(0x5000u,0xceb2u,0x5856u,0x20000u,
		0xceb2u,0,0x100000u));
	assert(!direct_after_copy.tail_direct(0x5000u,1u) && direct_after_copy.failed_closed);
	NsBoot3TransactionReceipt copy_after_direct = c5_ready();
	assert(copy_after_direct.tail_direct(0x5000u,1u));
	assert(!copy_after_direct.tail_copy_request(0x5000u,0xceb2u,0x5856u,0x20000u,
		0xceb2u,0,0x100000u) && copy_after_direct.failed_closed);
	NsBoot3TransactionReceipt short_destination = c5_ready();
	assert(short_destination.tail_copy_request(0x5000u,0xceb2u,0x5856u,0x800u,
		0xceb2u,0,0x100000u));
	assert(!short_destination.tail_copy_complete(0x800u,0x800u) &&
		short_destination.failed_closed);
	NsBoot3TransactionReceipt overflow = c5_ready();
	overflow.relocated_origin = 0xffff8000u;
	assert(!overflow.tail_copy_request(0xffff8000u,0xceb2u,0,0x20000u,0xceb2u,
		0,0x100000u) && overflow.failed_closed);
	NsBoot3TransactionReceipt range = c5_ready();
	assert(!range.tail_copy_request(0x5000u,0xceb2u,0x5856u,0xf8000u,0xceb2u,
		0,0x100000u) && range.failed_closed);
	return 0;
}
