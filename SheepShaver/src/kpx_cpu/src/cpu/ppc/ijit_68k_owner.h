#ifndef NS_IJIT_68K_OWNER_H
#define NS_IJIT_68K_OWNER_H

#include <stddef.h>
#include <stdint.h>

/*
 * Bounded model of the v02.27 Apple 68k dynamic recompiler's publication
 * grammar.  Numeric cache containment is deliberately insufficient: a record
 * becomes executable ownership only after the ROM has published its cache,
 * source-key slot and frontier in the observed order.  This prevents a stale
 * or merely look-alike PPC interval from being attributed to a 68k opcode.
 */
class NsIjit68kOwner {
public:
	enum { kMaxInstructions = 256, kMaxBlocks = 32 };
	enum CloseKind { NEXT_SOURCE, TERMINAL_SOURCE };
	enum Classification {
		DISABLED, AUTHENTICATED, BLOCK_OWNED, INSTRUCTION_UNDETERMINED,
		EMPTY_INTERVAL, OUTSIDE, AMBIGUOUS, STALE, REJECTED
	};
	/* AMBIGUOUS is defensive corruption handling. Normal construction cannot
	 * produce it because seal() rejects overlapping live blocks. */
	enum AbortReason {
		ABORT_7782C, ABORT_70234, ABORT_CAPACITY, ABORT_OVERLAP,
		ABORT_PROTOCOL
	};
	enum AbortEventResult { ABORT_EVENT_NONE, ABORT_EVENT_7782C,
		ABORT_EVENT_70234, ABORT_EVENT_REJECTED };

	struct Instruction {
		uint32_t source_ea, opcode, gen_lo, gen_hi;
	};
	struct Fetch { uint32_t source_ea, opcode; };
	struct Block {
		uint64_t admission_epoch, generation, revision;
		uint32_t source_key, slot_ea, gen_lo, gen_hi, frontier;
		uint32_t source_origin, allocator_base, hard_end;
		uint32_t hash_table_base, hash_table_end;
		uint32_t source_hash, block_hash;
		Instruction instructions[kMaxInstructions];
		unsigned instruction_count;
		bool valid;
	};
	struct Revalidation {
		uint32_t source_key, slot_ea, slot_source_key, slot_generated_entry;
		uint32_t hash_table_base, hash_table_end;
		uint32_t allocator_base, frontier, hard_end;
		uint32_t source_hash, block_hash;
		uint32_t fetched_source_ea, fetched_opcode;
		bool instruction_fetch_valid;
		uint64_t admission_epoch;
	};
	struct Result {
		Classification classification;
		uint64_t admission_epoch, generation, revision;
		uint32_t source_ea, opcode, gen_lo, gen_hi;
		Result() : classification(OUTSIDE), admission_epoch(0), generation(0), revision(0),
			source_ea(0), opcode(0), gen_lo(0), gen_hi(0) {}
	};
	struct RomEvent {
		uint32_t static_pc, runtime_pc, opcode, active_edp;
	};

	NsIjit68kOwner() : next_generation_(0), epoch_counter_(0), current_epoch_(0) { reset(false); }
	void reset(bool enabled) {
		advance_epoch();
		enabled_ = enabled; admitted_ = false; building_ = false;
		cache_started_ = false; cache_finished_ = false;
		activation_stage_ = publish_stage_ = 0; count_ = 0;
		abort_count_ = 0; last_abort_ = ABORT_PROTOCOL;
		rom_admitted_ = false; runtime_rom_base_ = active_edp_ = 0; clear_build();
		for (unsigned i = 0; i < kMaxBlocks; ++i) blocks_[i].valid = false;
	}
	bool enabled() const { return enabled_; }
	unsigned block_count() const { return count_; }
	unsigned abort_count() const { return abort_count_; }
	AbortReason last_abort() const { return last_abort_; }
	const Block &block(unsigned i) const { return blocks_[i]; }
	bool admit_v0227(uint32_t runtime_rom_base, const uint8_t observed_sha256[32],
		uint32_t active_edp)
	{
		static const uint8_t v0227_sha256[32] = {
			0x0b,0xc7,0xa4,0xa4,0x43,0xa4,0x78,0x0c,0x4e,0x9f,0x13,0x56,0x13,0x01,0xd8,0x81,
			0x77,0x0e,0x03,0x66,0x84,0xa8,0xbb,0x55,0xdf,0xdc,0x1c,0xd7,0x54,0x6d,0x59,0xd8
		};
		bool hash_match = observed_sha256 != 0;
		for (unsigned i = 0; hash_match && i < 32; ++i)
			hash_match = observed_sha256[i] == v0227_sha256[i];
		/* v02.27's copied DR image maps static 0x50300000 at 0x68000000;
		 * this relocation base makes 0x5036d88c execute at 0x6806d88c. */
		const bool image_ok = enabled_ && runtime_rom_base == 0x67d00000u &&
			active_edp != 0 && hash_match;
		const bool identity_changed = runtime_rom_base_ != 0 &&
			(runtime_rom_base_ != runtime_rom_base || active_edp_ != active_edp);
		if (!image_ok || identity_changed) revoke_identity();
		if (image_ok) { rom_admitted_=true; runtime_rom_base_ = runtime_rom_base; active_edp_ = active_edp; }
		return image_ok;
	}

	/* FE05 has no PPC instruction named FE05.  Admission follows the exact
	 * selector-0x12 gate and state sequence, so an arbitrary PPC callback cannot
	 * self-declare the recompiler active. */
	bool activation_gate(const RomEvent &event, uint32_t d0)
	{
		if (!guard(event) || event.static_pc != 0x5036d88cu || d0 != 0x12u)
			return activation_abort();
		activation_stage_ = 1; return true;
	}
	bool activation_state(const RomEvent &event, uint32_t edp_7a0, uint32_t a0)
	{
		if (activation_stage_ != 1 || !guard(event) || event.static_pc != 0x5036d900u ||
			(edp_7a0 & 3u) != 3u || (a0 & 1u) == 0) return activation_abort();
		activation_stage_ = 2; return true;
	}
	bool activation_commit(const RomEvent &event, bool cr1_so_rose)
	{
		if (activation_stage_ != 2 || !guard(event) || event.static_pc != 0x5036d938u ||
			!cr1_so_rose) return activation_abort();
		activation_stage_ = 3; admitted_ = true; return true;
	}

	/* The d58 -> 70000 edge owns the old committed frontier. */
	bool open(const RomEvent &event, uint32_t source_key, uint32_t slot_ea,
		uint32_t hash_table_base, uint32_t hash_table_end,
		uint32_t allocator_base, uint32_t old_frontier, uint32_t hard_end)
	{
		if (!guard(event) || event.static_pc != 0x50377d58u || !admitted_ || building_ ||
			allocator_base > old_frontier || old_frontier > hard_end ||
			(allocator_base & 3u) != 0 || (old_frontier & 3u) != 0 ||
			(hard_end & 3u) != 0 || (slot_ea & 7u) != 0 ||
			(hash_table_base & 7u) != 0 || (hash_table_end & 7u) != 0 ||
			source_key < 2u || hash_table_base > slot_ea || slot_ea > UINT32_MAX - 8u ||
			slot_ea + 8u > hash_table_end) return protocol_abort();
		clear_build(); building_ = true; build_.admission_epoch=current_epoch_;
		build_.generation = next_generation_++;
		build_.revision = 1; build_.source_key = source_key;
		build_.source_origin = source_key - 2u;
		build_.slot_ea = slot_ea; build_.gen_lo = old_frontier;
		build_.hash_table_base = hash_table_base; build_.hash_table_end = hash_table_end;
		build_.allocator_base = allocator_base; build_.hard_end = hard_end;
		allocator_base_ = allocator_base; hard_end_ = hard_end;
		return true;
	}
	/* Pass 1's 7005c fetch ledger authenticates a whole source block only. */
	bool pass1(const RomEvent &event, uint32_t source_ea, uint32_t opcode)
	{
		if (!building_ || terminal_seen_ || emission_started_ || !guard(event) ||
			event.static_pc != 0x5037005cu)
			return protocol_abort();
		if (fetch_count_ >= kMaxInstructions) return abort(ABORT_CAPACITY);
		if (fetch_count_ == 0 && source_ea != build_.source_origin) return protocol_abort();
		if (fetch_count_ && source_ea <= fetches_[fetch_count_ - 1].source_ea)
			return protocol_abort();
		fetches_[fetch_count_].source_ea = source_ea;
		fetches_[fetch_count_].opcode = opcode; ++fetch_count_;
		return true;
	}
	bool emission_start(const RomEvent &event)
	{
		if (!building_ || emission_started_ || !fetch_count_ || !guard(event) ||
			event.static_pc != 0x50370180u) return protocol_abort();
		emission_started_ = true; fetch_cursor_ = 0; return true;
	}

	/* 701b8 is after the adjusted source fetch and immediately before template
	 * emission. gen_lo=r30+4 excludes the compiler's shared block prologue. */
	bool source(const RomEvent &event, uint32_t source_ea, uint32_t opcode, uint32_t r30)
	{
		if (!building_ || terminal_seen_ || !guard(event) || event.static_pc != 0x503701b8u ||
			!emission_started_ || fetch_cursor_ >= fetch_count_ ||
			fetches_[fetch_cursor_].source_ea != source_ea ||
			fetches_[fetch_cursor_].opcode != opcode ||
			open_instruction_) return protocol_abort();
		if (build_.instruction_count >= kMaxInstructions) return abort(ABORT_CAPACITY);
		if (r30 >= UINT32_MAX - 4u) return abort(ABORT_OVERLAP);
		const uint32_t gen_lo = r30 + 4u;
		if ((gen_lo & 3u) != 0 || gen_lo < build_.gen_lo || gen_lo > hard_end_)
			return abort(ABORT_OVERLAP);
		Instruction &ins = build_.instructions[build_.instruction_count];
		ins.source_ea = source_ea; ins.opcode = opcode; ins.gen_lo = gen_lo;
		ins.gen_hi = gen_lo; open_instruction_ = true;
		return true;
	}

	/* 7018c and 701dc are the only audited closures.  Equal endpoints are kept
	 * as EMPTY_INTERVAL rather than widened onto a neighbour's generated code. */
	bool close(const RomEvent &event, CloseKind kind, uint32_t r30)
	{
		const uint32_t expected_pc = kind == NEXT_SOURCE ? 0x5037018cu : 0x503701dcu;
		if (!building_ || !guard(event) || event.static_pc != expected_pc || !open_instruction_)
			return protocol_abort();
		if (r30 >= UINT32_MAX - 4u) return abort(ABORT_OVERLAP);
		const uint32_t gen_hi = r30 + 4u;
		Instruction &ins = build_.instructions[build_.instruction_count];
		if ((gen_hi & 3u) != 0 || gen_hi < ins.gen_lo || gen_hi > hard_end_)
			return abort(ABORT_OVERLAP);
		ins.gen_hi = gen_hi;
		if (build_.instruction_count &&
			ins.gen_lo < build_.instructions[build_.instruction_count - 1].gen_hi)
			return abort(ABORT_OVERLAP);
		++build_.instruction_count; ++fetch_cursor_; open_instruction_ = false;
		if (kind == TERMINAL_SOURCE) {
			if (fetch_cursor_ != fetch_count_) return protocol_abort();
			terminal_seen_ = true; terminal_gen_hi_ = gen_hi;
		}
		return true;
	}

	/* Cache maintenance must start at 70208 and finish at 70228.  Intermediate
	 * loop iterations are intentionally opaque; neither endpoint alone seals it. */
	bool cache_publish(const RomEvent &event)
	{
		if (!building_ || !terminal_seen_ || !guard(event)) return protocol_abort();
		const uint32_t pc = event.static_pc;
		if (pc == 0x50370208u && !cache_started_) { cache_started_ = true; return true; }
		if (pc == 0x50370228u && cache_started_) { cache_finished_ = true; return true; }
		if (cache_started_ && !cache_finished_ && pc > 0x50370208u && pc < 0x50370228u)
			return true;
		return protocol_abort();
	}

	/* d70 publishes generated entry, d74 publishes source key, and d8c commits
	 * the frontier.  Reordering fails closed because execution could otherwise
	 * be assigned to bytes the guest has not made authoritative. */
	bool commit(const RomEvent &event, uint32_t value)
	{
		if (!building_ || !cache_finished_ || !guard(event)) return protocol_abort();
		const uint32_t pc = event.static_pc;
		if (publish_stage_ == 0 && pc == 0x50377d70u && value == build_.gen_lo)
			{ pending_generated_entry_ = value; publish_stage_ = 1; return true; }
		if (publish_stage_ == 1 && pc == 0x50377d74u && value == build_.source_key)
			{ pending_source_key_ = value; publish_stage_ = 2; return true; }
		if (publish_stage_ == 2 && pc == 0x50377d8cu && value == terminal_gen_hi_ &&
			value >= build_.gen_lo && value <= hard_end_ && (value & 3u) == 0) {
			pending_frontier_ = value; publish_stage_ = 3; return true; }
		return protocol_abort();
	}
	/* This is a post-store readback, separate from observing d8c pre-execution. */
	bool confirm_publication(uint32_t visible_slot_generated_entry,
		uint32_t visible_slot_source_key, uint32_t visible_edp_b20)
	{
		if (!building_ || publish_stage_ != 3 ||
			visible_slot_generated_entry != pending_generated_entry_ ||
			visible_slot_source_key != pending_source_key_ ||
			visible_edp_b20 != terminal_gen_hi_ || visible_edp_b20 != pending_frontier_)
			return protocol_abort();
		build_.gen_hi = build_.frontier = visible_edp_b20; publish_stage_ = 4;
		return true;
	}

	bool seal(uint32_t source_hash, uint32_t block_hash)
	{
		if (!building_ || open_instruction_ || !terminal_seen_ || publish_stage_ != 4)
			return protocol_abort();
		if (!build_.instruction_count || build_.gen_hi <
			build_.instructions[build_.instruction_count - 1].gen_hi)
			return abort(ABORT_OVERLAP);
		for (unsigned i = 0; i < count_; ++i) if (blocks_[i].valid &&
			build_.gen_lo < blocks_[i].gen_hi && build_.gen_hi > blocks_[i].gen_lo)
			return abort(ABORT_OVERLAP);
		compact_invalid();
		if (count_ >= kMaxBlocks) return abort(ABORT_CAPACITY);
		build_.source_hash = source_hash; build_.block_hash = block_hash;
		build_.valid = true; blocks_[count_++] = build_; building_ = false;
		return true;
	}

	AbortEventResult abort_event(const RomEvent &event) {
		if (!rom_admitted_ || !admitted_) return ABORT_EVENT_NONE;
		if (!guard(event)) { protocol_abort(); return ABORT_EVENT_REJECTED; }
		/* These PCs are shared reachability until activation owns an open build. */
		if (!building_) return ABORT_EVENT_NONE;
		if (event.static_pc == 0x5037782cu) {
			abort(ABORT_7782C); return ABORT_EVENT_7782C;
		}
		if (event.static_pc == 0x50370234u) {
			abort(ABORT_70234); return ABORT_EVENT_70234;
		}
		protocol_abort(); return ABORT_EVENT_REJECTED;
	}
	void full_reset() {
		advance_epoch();
		building_ = false; clear_build();
		for (unsigned i = 0; i < count_; ++i) blocks_[i].valid = false;
		count_ = 0;
	}
	void evict(uint32_t lo, uint32_t hi) { invalidate_range(lo, hi); }

	/* A lazy-link write revises only one uniquely owned interval.  Multiple
	 * candidates are invalidated instead of guessed between. */
	bool lazy_link(uint32_t patch_ea, uint32_t new_block_hash)
	{
		Block *owner = 0; unsigned matches = 0;
		if ((patch_ea & 3u) != 0 || patch_ea + 4u < patch_ea) return false;
		for (unsigned i = 0; i < count_; ++i) if (blocks_[i].valid &&
			patch_ea >= blocks_[i].gen_lo && patch_ea + 4u <= blocks_[i].gen_hi)
			{ owner = &blocks_[i]; ++matches; }
		if (matches != 1) { if (matches > 1) invalidate_range(patch_ea, patch_ea + 4u); return false; }
		owner->block_hash = new_block_hash; ++owner->revision; return true;
	}

	Result classify(uint32_t ppc_pc, const Revalidation &now) const
	{
		Result result;
		if (!enabled_) { result.classification = DISABLED; return result; }
		if (!rom_admitted_ || !admitted_) { result.classification=REJECTED; return result; }
		if ((ppc_pc & 3u) != 0) { result.classification = REJECTED; return result; }
		const Block *candidate = 0; unsigned candidates = 0;
		for (unsigned i = 0; i < count_; ++i) if (blocks_[i].valid &&
			ppc_pc >= blocks_[i].gen_lo && ppc_pc < blocks_[i].gen_hi)
			{ candidate = &blocks_[i]; ++candidates; }
		if (!candidates) return result;
		if (candidates != 1) { result.classification = AMBIGUOUS; return result; }
		result.admission_epoch=candidate->admission_epoch;
		result.generation = candidate->generation; result.revision = candidate->revision;
		if (now.source_key != candidate->source_key || now.slot_ea != candidate->slot_ea ||
			now.admission_epoch != candidate->admission_epoch || (now.frontier & 3u) != 0 ||
			now.slot_source_key != candidate->source_key ||
			now.slot_generated_entry != candidate->gen_lo ||
			now.hash_table_base != candidate->hash_table_base ||
			now.hash_table_end != candidate->hash_table_end ||
			now.allocator_base != candidate->allocator_base ||
			now.hard_end != candidate->hard_end || now.frontier < candidate->gen_hi ||
			now.frontier > candidate->hard_end ||
			now.source_hash != candidate->source_hash ||
			now.block_hash != candidate->block_hash) {
			result.classification = STALE; return result;
		}
		unsigned matches = 0; const Instruction *owner = 0; bool empty = false;
		for (unsigned i = 0; i < candidate->instruction_count; ++i) {
			const Instruction &ins = candidate->instructions[i];
			if (ins.gen_lo == ins.gen_hi && ppc_pc == ins.gen_lo) empty = true;
			if (ppc_pc >= ins.gen_lo && ppc_pc < ins.gen_hi) { owner = &ins; ++matches; }
		}
		if (matches > 1) { result.classification = AMBIGUOUS; return result; }
		if (matches == 1) {
			/* Runtime wiring must populate these through instruction-fetch
			 * authority, never NATMEM_EMU or recursive data-MMU lookup. */
			if (!now.instruction_fetch_valid || now.fetched_source_ea != owner->source_ea ||
				now.fetched_opcode != owner->opcode) {
				result.classification = STALE; return result;
			}
			result.classification = AUTHENTICATED; result.source_ea = owner->source_ea;
			result.opcode = owner->opcode; result.gen_lo = owner->gen_lo; result.gen_hi = owner->gen_hi;
			return result;
		}
		if (empty) result.classification = EMPTY_INTERVAL;
		else if (ppc_pc < candidate->instructions[0].gen_lo ||
			ppc_pc >= candidate->instructions[candidate->instruction_count - 1].gen_hi)
			result.classification = BLOCK_OWNED;
		else result.classification = INSTRUCTION_UNDETERMINED;
		return result;
	}
	static uint32_t admitted_site_opcode(uint32_t pc) { return expected_opcode(pc); }

private:
	void revoke_identity() {
		advance_epoch();
		admitted_ = false; rom_admitted_ = false; activation_stage_ = 0;
		for (unsigned i=0;i<count_;++i) blocks_[i].valid=false;
		count_=0; clear_build();
	}
	void advance_epoch() {
		if (epoch_counter_ != UINT64_MAX) current_epoch_=++epoch_counter_;
		else { enabled_=false; current_epoch_=UINT64_MAX; }
		if (next_generation_==0) next_generation_=1;
		else if (next_generation_!=UINT64_MAX) ++next_generation_;
	}
	void clear_build() {
		build_.valid = false; build_.instruction_count = 0; open_instruction_ = false;
		terminal_seen_ = false; emission_started_ = false; allocator_base_ = hard_end_ = 0;
		fetch_count_ = fetch_cursor_ = 0; pending_frontier_ = terminal_gen_hi_ = 0;
		pending_generated_entry_ = pending_source_key_ = 0;
		cache_started_ = cache_finished_ = false; publish_stage_ = 0;
	}
	bool guard(const RomEvent &event) const {
		const uint64_t relocated = (uint64_t)runtime_rom_base_ +
			(event.static_pc >= 0x50000000u ? event.static_pc - 0x50000000u : 0u);
		const uint32_t exact_opcode = expected_opcode(event.static_pc);
		return enabled_ && rom_admitted_ && event.active_edp == active_edp_ &&
			event.static_pc >= 0x50000000u &&
			relocated <= UINT32_MAX && event.runtime_pc == (uint32_t)relocated &&
			exact_opcode != 0 && event.opcode == exact_opcode;
	}
	static uint32_t expected_opcode(uint32_t pc) {
		switch (pc) {
		case 0x5036d88cu: return 0x2b880012u;
		case 0x5036d900u: return 0x809f07a0u;
		case 0x5036d938u: return 0x809f0a14u;
		case 0x50377d58u: return 0x4bff82a8u;
		case 0x5037005cu: case 0x503701b8u: return 0x7f78baaeu;
		case 0x50370180u: return 0x83df0b2cu;
		case 0x5037018cu: return 0x418800a9u;
		case 0x503701dcu: return 0x41880059u;
		case 0x50370208u: return 0x807f0b20u;
		case 0x50370228u: return 0x4c00012cu;
		case 0x50377d70u: return 0x90830004u;
		case 0x50377d74u: return 0x93030000u;
		case 0x50377d8cu: return 0x93df0b20u;
		case 0x5037782cu: return 0xab78fffeu;
		case 0x50370234u: return 0xa0bf0b36u;
		default: return 0u;
		}
	}
	bool protocol_abort() { return abort(ABORT_PROTOCOL); }
	bool activation_abort() {
		activation_stage_ = 0; admitted_ = false; return abort(ABORT_PROTOCOL);
	}
	bool abort(AbortReason reason) {
		++abort_count_; last_abort_ = reason; building_ = false; clear_build(); return false;
	}
	void invalidate_range(uint32_t lo, uint32_t hi) {
		if (hi <= lo) return;
		for (unsigned i = 0; i < count_; ++i) if (blocks_[i].valid &&
			lo < blocks_[i].gen_hi && hi > blocks_[i].gen_lo) blocks_[i].valid = false;
	}
	void compact_invalid() {
		unsigned out = 0;
		for (unsigned i = 0; i < count_; ++i)
			if (blocks_[i].valid) blocks_[out++] = blocks_[i];
		count_ = out;
	}

	bool enabled_, rom_admitted_, admitted_, building_, open_instruction_, terminal_seen_;
	bool emission_started_;
	bool cache_started_, cache_finished_;
	unsigned activation_stage_, publish_stage_, count_, abort_count_;
	uint64_t next_generation_, epoch_counter_, current_epoch_;
	uint32_t runtime_rom_base_, active_edp_, allocator_base_, hard_end_;
	unsigned fetch_count_, fetch_cursor_;
	uint32_t pending_frontier_, terminal_gen_hi_, pending_generated_entry_, pending_source_key_;
	AbortReason last_abort_;
	Fetch fetches_[kMaxInstructions];
	Block build_, blocks_[kMaxBlocks];
};

#endif
