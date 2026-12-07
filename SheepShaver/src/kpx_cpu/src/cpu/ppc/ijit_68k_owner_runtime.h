#ifndef NS_IJIT_68K_OWNER_RUNTIME_H
#define NS_IJIT_68K_OWNER_RUNTIME_H

#include "ijit_68k_owner.h"
#include <stdint.h>

struct NsIjitOwnerCpuView {
	uint32_t gpr[32];
	uint32_t cr;
};

typedef bool (*NsIjitOwnerRead32)(void *, uint32_t, uint32_t *);

class NsIjit68kOwnerRuntime {
public:
	enum Verdict { OFF, CALIBRATING, COMPLETE, INCONCLUSIVE };
	struct Counters {
		uint64_t pre, post, accepted, rejected, read_faults, successor_faults;
		uint64_t receipts, lost, sealed, abort_7782c, abort_70234;
		uint64_t pre_callbacks, post_callbacks, unmodeled_pre, modeled_site_pre;
		uint64_t selector_compare, selector12_candidate, selector_non12_ignored;
		uint64_t pending_armed, pending_post_matched, pending_post_missing_or_wrong;
		uint64_t abort_none_7782c, abort_none_70234;
		uint64_t site_pre[16];
		uint32_t first_reject_pc, first_reject_opcode, first_reject_reason;
	};
	NsIjit68kOwnerRuntime();
	void configure(bool calibrate, bool exact_v0227);
	bool armed() const { return verdict_ == CALIBRATING; }
	bool force_exact(uint32_t block_pc, unsigned words) const;
	void pre(uint32_t pc, uint32_t opcode, const NsIjitOwnerCpuView &cpu,
		NsIjitOwnerRead32 read32, void *opaque);
	void post(uint32_t prior_pc, uint32_t successor_pc,
		const NsIjitOwnerCpuView &cpu, NsIjitOwnerRead32 read32, void *opaque);
	void terminate();
	Verdict verdict() const { return verdict_; }
	const Counters &counters() const { return counters_; }
	const NsIjit68kOwner &owner() const { return owner_; }
	const char *summary() const;

private:
	bool event(uint32_t pc, uint32_t opcode, uint32_t edp,
		NsIjit68kOwner::RomEvent *out) const;
	bool read(NsIjitOwnerRead32 fn, void *opaque, uint32_t ea, uint32_t *out);
	void fail(bool successor);
	bool bump(uint64_t &counter);
	void missing_pending();
	void receipt();
	uint32_t digest_words(NsIjitOwnerRead32 fn, void *opaque,
		uint32_t lo, uint32_t hi, bool *ok);

	NsIjit68kOwner owner_;
	Verdict verdict_;
	Counters counters_;
	uint32_t edp_, pending_pc_, pending_opcode_, source_hash_;
	NsIjitOwnerCpuView pending_cpu_;
	bool pending_, prior_cr1_so_;
	uint32_t context_pc_, context_opcode_, context_reason_;
};

bool ns_m18_ijit_owner_requested();

#endif
