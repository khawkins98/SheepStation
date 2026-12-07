#include "ijit_68k_owner.h"
#include <assert.h>

static NsIjit68kOwner::Revalidation live(uint32_t hash = 0x5678u)
{
	NsIjit68kOwner::Revalidation r = {0x3002u,0x2000u,0x3002u,0x8000u,
		0x1f00u,0x2100u,0x8000u,0x8080u,0x9000u,0x1234u,hash,
		0x3000u,0x4e71u,true,2};
	return r;
}

static NsIjit68kOwner::RomEvent ev(uint32_t pc)
{
	NsIjit68kOwner::RomEvent e = {pc, 0x67d00000u + (pc - 0x50000000u),
		NsIjit68kOwner::admitted_site_opcode(pc), 0x7000u};
	return e;
}

static const uint8_t *valid_sha()
{
	static const uint8_t sha[32] = {
		0x0b,0xc7,0xa4,0xa4,0x43,0xa4,0x78,0x0c,0x4e,0x9f,0x13,0x56,0x13,0x01,0xd8,0x81,
		0x77,0x0e,0x03,0x66,0x84,0xa8,0xbb,0x55,0xdf,0xdc,0x1c,0xd7,0x54,0x6d,0x59,0xd8
	};
	return sha;
}

static void arm(NsIjit68kOwner &o)
{
	o.reset(true);
	assert(o.admit_v0227(0x67d00000u, valid_sha(), 0x7000u));
}

static void activate(NsIjit68kOwner &o)
{
	assert(o.activation_gate(ev(0x5036d88c),0x12));
	assert(o.activation_state(ev(0x5036d900),3,1));
	assert(o.activation_commit(ev(0x5036d938),true));
}

static void seal_fixture(NsIjit68kOwner &o)
{
	activate(o);
	assert(o.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100, 0x8000, 0x8000, 0x9000));
	assert(o.pass1(ev(0x5037005c), 0x3000, 0x4e71));
	assert(o.pass1(ev(0x5037005c), 0x3002, 0x4e75));
	assert(o.emission_start(ev(0x50370180)));
	assert(o.source(ev(0x503701b8), 0x3000, 0x4e71, 0x800c));
	assert(o.close(ev(0x5037018c), NsIjit68kOwner::NEXT_SOURCE, 0x803c));
	assert(o.source(ev(0x503701b8), 0x3002, 0x4e75, 0x804c));
	assert(o.close(ev(0x503701dc), NsIjit68kOwner::TERMINAL_SOURCE, 0x807c));
	assert(o.cache_publish(ev(0x50370208)));
	assert(o.cache_publish(ev(0x50370228)));
	assert(o.commit(ev(0x50377d70), 0x8000));
	assert(o.commit(ev(0x50377d74),0x3002));
	assert(o.commit(ev(0x50377d8c), 0x8080));
	assert(o.confirm_publication(0x8000,0x3002, 0x8080));
	assert(o.seal(0x1234, 0x5678));
}

static void terminal_fixture(NsIjit68kOwner &o)
{
	activate(o);
	assert(o.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,
		0x1000,0x1000,0x2000));
	assert(o.pass1(ev(0x5037005c),0x3000,0x4e71));
	assert(o.emission_start(ev(0x50370180)));
	assert(o.source(ev(0x503701b8),0x3000,0x4e71,0x100c));
	assert(o.close(ev(0x503701dc),NsIjit68kOwner::TERMINAL_SOURCE,0x101c));
}

static void publication_fixture(NsIjit68kOwner &o)
{
	terminal_fixture(o);
	assert(o.cache_publish(ev(0x50370208)) && o.cache_publish(ev(0x50370228)));
	assert(o.commit(ev(0x50377d70),0x1000));
	assert(o.commit(ev(0x50377d74),0x3002));
	assert(o.commit(ev(0x50377d8c),0x1020));
}

int main()
{
	NsIjit68kOwner off;
	assert(!off.enabled());
	assert(off.classify(0x8020, live()).classification == NsIjit68kOwner::DISABLED);
	assert(!off.activation_gate(ev(0x5036d88c),0x12));
	NsIjit68kOwner wrong_image; wrong_image.reset(true);
	uint8_t wrong_sha[32] = {}; assert(!wrong_image.admit_v0227(0x68000000,wrong_sha,0x7000));

	NsIjit68kOwner bad_fe05; arm(bad_fe05);
	assert(!bad_fe05.activation_gate(ev(0x5036d88c),0x11));
	assert(!bad_fe05.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100, 0x8000, 0x8000, 0x9000));
	assert(bad_fe05.last_abort() == NsIjit68kOwner::ABORT_PROTOCOL);
	NsIjit68kOwner bad_geometry; arm(bad_geometry); activate(bad_geometry);
	assert(!bad_geometry.open(ev(0x50377d58),1,0x2000,0x1f00,0x2100,
		0x1000,0x1000,0x2000)); /* source-key underflow */
	arm(bad_geometry); activate(bad_geometry);
	assert(!bad_geometry.open(ev(0x50377d58),0,0x2000,0x1f00,0x2100,
		0x1000,0x1000,0x2000)); /* zero key cannot wrap to a source origin */
	arm(bad_geometry); activate(bad_geometry);
	assert(!bad_geometry.open(ev(0x50377d58),0x3002,0x2004,0x1f00,0x2100,
		0x1000,0x1000,0x2000)); /* hash slots are eight-byte records */
	arm(bad_geometry); activate(bad_geometry);
	assert(!bad_geometry.open(ev(0x50377d58),0x3002,0x2200,0x1f00,0x2100,
		0x1000,0x1000,0x2000)); /* slot outside authenticated b04 table */
	arm(bad_geometry); activate(bad_geometry);
	assert(bad_geometry.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,
		0x1000,0x1000,0x2000));
	assert(!bad_geometry.pass1(ev(0x5037005c),0x2ffe,0x4e71));

	NsIjit68kOwner owner; arm(owner); seal_fixture(owner);
	assert(owner.block_count() == 1);
	NsIjit68kOwner::Result r = owner.classify(0x8020, live());
	assert(r.classification == NsIjit68kOwner::AUTHENTICATED &&
		r.source_ea == 0x3000 && r.opcode == 0x4e71 && r.gen_lo == 0x8010);
	assert(owner.classify(0x8008, live()).classification == NsIjit68kOwner::BLOCK_OWNED);
	assert(owner.classify(0x8044, live()).classification == NsIjit68kOwner::INSTRUCTION_UNDETERMINED);
	assert(owner.classify(0x8080, live()).classification == NsIjit68kOwner::OUTSIDE);
	assert(owner.classify(0x8022, live()).classification == NsIjit68kOwner::REJECTED);
	assert(owner.classify(0x9000, live()).classification == NsIjit68kOwner::OUTSIDE);
	assert(owner.classify(0x8020, live(0x5679)).classification == NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation wrong_slot = live(); wrong_slot.slot_source_key = 0x1002;
	assert(owner.classify(0x8020, wrong_slot).classification == NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation allocator_drift = live(); allocator_drift.allocator_base += 4;
	assert(owner.classify(0x8020, allocator_drift).classification == NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation table_base_drift = live(); table_base_drift.hash_table_base -= 8;
	assert(owner.classify(0x8020, table_base_drift).classification == NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation table_end_drift = live(); table_end_drift.hash_table_end += 8;
	assert(owner.classify(0x8020, table_end_drift).classification == NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation entry_drift = live(); entry_drift.slot_generated_entry += 4;
	assert(owner.classify(0x8020, entry_drift).classification == NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation frontier_drift = live(); frontier_drift.frontier -= 4;
	assert(owner.classify(0x8020, frontier_drift).classification == NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation frontier_append = live(); frontier_append.frontier = 0x8100;
	assert(owner.classify(0x8020, frontier_append).classification == NsIjit68kOwner::AUTHENTICATED);
	frontier_append.frontier=0x9004;
	assert(owner.classify(0x8020, frontier_append).classification == NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation hard_end_drift = live(); hard_end_drift.hard_end += 4;
	assert(owner.classify(0x8020, hard_end_drift).classification == NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation source_mutation = live(); source_mutation.source_hash ^= 1u;
	assert(owner.classify(0x8020, source_mutation).classification == NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation block_mutation = live(); block_mutation.block_hash ^= 1u;
	assert(owner.classify(0x8020, block_mutation).classification == NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation bad_fetch = live(); bad_fetch.fetched_opcode = 0x4e75;
	assert(owner.classify(0x8020, bad_fetch).classification == NsIjit68kOwner::STALE);
	/* Publishing B advances the allocator frontier but cannot stale A merely
	 * because A's historical commit frontier was earlier. */
	activate(owner);
	assert(owner.open(ev(0x50377d58),0x4002,0x2008,0x1f00,0x2100,0x8000,0x8080,0x9000));
	assert(owner.pass1(ev(0x5037005c),0x4000,0x4e71));
	assert(owner.emission_start(ev(0x50370180)));
	assert(owner.source(ev(0x503701b8),0x4000,0x4e71,0x808c));
	assert(owner.close(ev(0x503701dc),NsIjit68kOwner::TERMINAL_SOURCE,0x80bc));
	assert(owner.cache_publish(ev(0x50370208))&&owner.cache_publish(ev(0x50370228)));
	assert(owner.commit(ev(0x50377d70),0x8080)&&owner.commit(ev(0x50377d74),0x4002)&&
		owner.commit(ev(0x50377d8c),0x80c0));
	assert(owner.confirm_publication(0x8080,0x4002,0x80c0)&&owner.seal(0x2222,0x3333));
	NsIjit68kOwner::Revalidation after_b=live();after_b.frontier=0x80c0;
	assert(owner.classify(0x8020,after_b).classification==NsIjit68kOwner::AUTHENTICATED);

	uint8_t bad_sha[32]={};
	NsIjit68kOwner revoked_hash; arm(revoked_hash); seal_fixture(revoked_hash);
	assert(!revoked_hash.admit_v0227(0x67d00000u,bad_sha,0x7000));
	assert(revoked_hash.classify(0x8020,live()).classification==NsIjit68kOwner::REJECTED);
	NsIjit68kOwner revoked_edp; arm(revoked_edp); seal_fixture(revoked_edp);
	assert(revoked_edp.admit_v0227(0x67d00000u,valid_sha(),0x7001));
	assert(revoked_edp.classify(0x8020,live()).classification==NsIjit68kOwner::REJECTED);
	NsIjit68kOwner revoked_base; arm(revoked_base); seal_fixture(revoked_base);
	assert(!revoked_base.admit_v0227(0x68000000u,valid_sha(),0x7000));
	assert(revoked_base.classify(0x8020,live()).classification==NsIjit68kOwner::REJECTED);
	NsIjit68kOwner aba;arm(aba);seal_fixture(aba);
	NsIjit68kOwner::Revalidation old_token=live();
	const uint64_t old_epoch=aba.block(0).admission_epoch;
	aba.full_reset();seal_fixture(aba);
	assert(aba.block(0).admission_epoch!=old_epoch);
	assert(aba.classify(0x8020,old_token).classification==NsIjit68kOwner::STALE);
	NsIjit68kOwner::Revalidation new_token=live();new_token.admission_epoch=aba.block(0).admission_epoch;
	assert(aba.classify(0x8020,new_token).classification==NsIjit68kOwner::AUTHENTICATED);

	assert(owner.lazy_link(0x8004, 0x9abc)); /* shared/block-only prefix */
	assert(owner.block(0).revision == 2);
	assert(owner.classify(0x8020, live()).classification == NsIjit68kOwner::STALE);
	assert(owner.classify(0x8020, live(0x9abc)).classification == NsIjit68kOwner::AUTHENTICATED);
	assert(owner.lazy_link(0x8020, 0x9abd)); /* instruction-owned interval */
	assert(owner.block(0).revision == 3);
	assert(!owner.lazy_link(0x9000, 0x9abe));
	owner.evict(0x8010, 0x8014);
	assert(owner.classify(0x8020, live(0x9abc)).classification == NsIjit68kOwner::OUTSIDE);

	NsIjit68kOwner empty; arm(empty);
	activate(empty);
	assert(empty.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x2000));
	assert(empty.pass1(ev(0x5037005c),0x3000,0x4e71));
	assert(empty.pass1(ev(0x5037005c),0x3002,0x4e75));
	assert(empty.emission_start(ev(0x50370180)));
	assert(empty.source(ev(0x503701b8),0x3000,0x4e71,0x1010 - 4u));
	assert(empty.close(ev(0x5037018c),NsIjit68kOwner::NEXT_SOURCE,0x1010 - 4u));
	assert(empty.source(ev(0x503701b8),0x3002,0x4e75,0x1010 - 4u));
	assert(empty.close(ev(0x503701dc),NsIjit68kOwner::TERMINAL_SOURCE,0x1010 - 4u));
	assert(empty.cache_publish(ev(0x50370208)) && empty.cache_publish(ev(0x50370228)));
	assert(empty.commit(ev(0x50377d70),0x1000));
	assert(empty.commit(ev(0x50377d74),0x3002));
	assert(empty.commit(ev(0x50377d8c),0x1010));
	assert(empty.confirm_publication(0x1000,0x3002,0x1010));
	assert(empty.seal(3, 4));
	NsIjit68kOwner::Revalidation er = {0x3002,0x2000,0x3002,0x1000,
		0x1f00,0x2100,0x1000,0x1010,0x2000,3,4,
		0x3002,0x4e75,true,2};
	assert(empty.classify(0x1010, er).classification == NsIjit68kOwner::OUTSIDE);
	/* Empty sources own no byte and are never widened to make an owner. */
	assert(empty.block(0).instructions[0].gen_lo == empty.block(0).instructions[0].gen_hi);

	/* Pass 1 authenticates fetched bytes but cannot mint ownership alone. */
	NsIjit68kOwner pass1_only; arm(pass1_only);
	activate(pass1_only);
	assert(pass1_only.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x2000));
	assert(pass1_only.pass1(ev(0x5037005c),0x3000,4));
	assert(pass1_only.block_count() == 0);
	assert(pass1_only.emission_start(ev(0x50370180)));
	assert(!pass1_only.pass1(ev(0x5037005c),5,6));

	NsIjit68kOwner mismatch; arm(mismatch); activate(mismatch);
	assert(mismatch.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x2000));
	assert(mismatch.pass1(ev(0x5037005c),0x3000,0x4e71));
	assert(mismatch.pass1(ev(0x5037005c),0x3002,0x4e75));
	assert(mismatch.emission_start(ev(0x50370180)));
	assert(!mismatch.source(ev(0x503701b8),0x3002,0x4e75,0x100c));
	assert(mismatch.block_count() == 0);

	NsIjit68kOwner duplicate; arm(duplicate); activate(duplicate);
	assert(duplicate.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x2000));
	assert(duplicate.pass1(ev(0x5037005c),0x3000,0x4e71));
	assert(!duplicate.pass1(ev(0x5037005c),0x3000,0x4e71));

	NsIjit68kOwner wrap; arm(wrap); activate(wrap);
	assert(wrap.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0,0,0xfffffffcu));
	assert(wrap.pass1(ev(0x5037005c),0x3000,0x4e71));
	assert(wrap.emission_start(ev(0x50370180)));
	assert(!wrap.source(ev(0x503701b8),0x3000,0x4e71,0xfffffffcu));

	NsIjit68kOwner capacity; arm(capacity); activate(capacity);
	assert(capacity.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x4000));
	for (unsigned i = 0; i < NsIjit68kOwner::kMaxInstructions; ++i)
		assert(capacity.pass1(ev(0x5037005c),0x3000 + i * 2u,0x4e71));
	assert(!capacity.pass1(ev(0x5037005c),0x4000,0x4e71));
	assert(capacity.last_abort() == NsIjit68kOwner::ABORT_CAPACITY);
	assert(capacity.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x4000));
	assert(capacity.pass1(ev(0x5037005c),0x3000,0x4e71));

	NsIjit68kOwner wrong_guard; arm(wrong_guard);
	NsIjit68kOwner::RomEvent bad = ev(0x5036d88c); bad.active_edp++;
	assert(!wrong_guard.activation_gate(bad,0x12));
	arm(wrong_guard); bad = ev(0x5036d88c); bad.runtime_pc += 4;
	assert(!wrong_guard.activation_gate(bad,0x12));
	arm(wrong_guard); bad = ev(0x5036d88c); bad.opcode ^= 1u;
	assert(!wrong_guard.activation_gate(bad,0x12));
	arm(wrong_guard);
	assert(!wrong_guard.activation_state(ev(0x5036d900),3,1));
	arm(wrong_guard);
	assert(!wrong_guard.activation_commit(ev(0x5036d938),true));
	arm(wrong_guard); assert(wrong_guard.activation_gate(ev(0x5036d88c),0x12));
	assert(!wrong_guard.activation_state(ev(0x5036d900),2,1));
	arm(wrong_guard); assert(wrong_guard.activation_gate(ev(0x5036d88c),0x12));
	assert(!wrong_guard.activation_state(ev(0x5036d900),3,0));
	arm(wrong_guard); assert(wrong_guard.activation_gate(ev(0x5036d88c),0x12));
	assert(wrong_guard.activation_state(ev(0x5036d900),3,1));
	assert(!wrong_guard.activation_commit(ev(0x5036d938),false));

	NsIjit68kOwner readback_entry; arm(readback_entry); publication_fixture(readback_entry);
	assert(!readback_entry.confirm_publication(0x1004,0x3002,0x1020));
	NsIjit68kOwner readback_source; arm(readback_source); publication_fixture(readback_source);
	assert(!readback_source.confirm_publication(0x1000,0x3004,0x1020));
	NsIjit68kOwner readback_frontier; arm(readback_frontier); publication_fixture(readback_frontier);
	assert(!readback_frontier.confirm_publication(0x1000,0x3002,0x1024));

	NsIjit68kOwner after_terminal_source; arm(after_terminal_source);
	terminal_fixture(after_terminal_source);
	assert(!after_terminal_source.source(ev(0x503701b8),0x3000,0x4e71,0x1020));
	NsIjit68kOwner after_terminal_pass; arm(after_terminal_pass);
	terminal_fixture(after_terminal_pass);
	assert(!after_terminal_pass.pass1(ev(0x5037005c),0x3002,0x4e75));
	NsIjit68kOwner after_terminal_cache; arm(after_terminal_cache);
	publication_fixture(after_terminal_cache);
	assert(!after_terminal_cache.cache_publish(ev(0x50370208)));
	NsIjit68kOwner after_terminal_commit; arm(after_terminal_commit);
	publication_fixture(after_terminal_commit);
	assert(!after_terminal_commit.commit(ev(0x50377d8c),0x1020));

	NsIjit68kOwner aborts; arm(aborts);
	assert(aborts.abort_event(ev(0x5037782c))==NsIjit68kOwner::ABORT_EVENT_NONE);
	activate(aborts);
	assert(aborts.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x2000));
	assert(aborts.abort_event(ev(0x5037782c))==NsIjit68kOwner::ABORT_EVENT_7782C);
	assert(aborts.last_abort() == NsIjit68kOwner::ABORT_7782C);
	assert(aborts.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x2000));
	assert(aborts.abort_event(ev(0x50370234))==NsIjit68kOwner::ABORT_EVENT_70234);
	assert(aborts.last_abort() == NsIjit68kOwner::ABORT_70234);
	NsIjit68kOwner wrong_abort_edp;arm(wrong_abort_edp);activate(wrong_abort_edp);
	assert(wrong_abort_edp.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x2000));
	NsIjit68kOwner::RomEvent wrong_abort=ev(0x5037782c);wrong_abort.active_edp++;
	assert(wrong_abort_edp.abort_event(wrong_abort)==NsIjit68kOwner::ABORT_EVENT_REJECTED);

	NsIjit68kOwner order; arm(order);
	activate(order);
	assert(order.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x2000));
	assert(order.pass1(ev(0x5037005c),0x3000,4));
	assert(order.emission_start(ev(0x50370180)));
	assert(order.source(ev(0x503701b8),0x3000,4,0x1010 - 4u));
	assert(order.close(ev(0x503701dc),NsIjit68kOwner::TERMINAL_SOURCE,0x1020 - 4u));
	assert(order.cache_publish(ev(0x50370208)) && order.cache_publish(ev(0x50370228)));
	assert(!order.commit(ev(0x50377d74),0x3002));
	assert(order.last_abort() == NsIjit68kOwner::ABORT_PROTOCOL);

	NsIjit68kOwner preconfirm; arm(preconfirm);
	activate(preconfirm);
	assert(preconfirm.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x2000));
	assert(preconfirm.pass1(ev(0x5037005c),0x3000,4));
	assert(preconfirm.emission_start(ev(0x50370180)));
	assert(preconfirm.source(ev(0x503701b8),0x3000,4,0x1010 - 4u));
	assert(preconfirm.close(ev(0x503701dc),NsIjit68kOwner::TERMINAL_SOURCE,0x1020 - 4u));
	assert(preconfirm.cache_publish(ev(0x50370208)) && preconfirm.cache_publish(ev(0x50370228)));
	assert(preconfirm.commit(ev(0x50377d70),0x1000));
	assert(preconfirm.commit(ev(0x50377d74),0x3002));
	assert(preconfirm.commit(ev(0x50377d8c),0x1020));
	assert(!preconfirm.seal(3,4));
	assert(preconfirm.block_count() == 0);

	NsIjit68kOwner overlap; arm(overlap);
	activate(overlap);
	assert(overlap.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,0x1000,0x1000,0x2000));
	assert(overlap.pass1(ev(0x5037005c),0x3000,4));
	assert(overlap.pass1(ev(0x5037005c),0x3002,6));
	assert(overlap.emission_start(ev(0x50370180)));
	assert(overlap.source(ev(0x503701b8),0x3000,4,0x1010 - 4u));
	assert(overlap.close(ev(0x5037018c),NsIjit68kOwner::NEXT_SOURCE,0x1030 - 4u));
	assert(overlap.source(ev(0x503701b8),0x3002,6,0x1020 - 4u));
	assert(!overlap.close(ev(0x503701dc),NsIjit68kOwner::TERMINAL_SOURCE,0x1040 - 4u));
	assert(overlap.last_abort() == NsIjit68kOwner::ABORT_OVERLAP);

	NsIjit68kOwner reuse; arm(reuse); activate(reuse);
	for (unsigned i = 0; i < NsIjit68kOwner::kMaxBlocks; ++i) {
		const uint32_t base = 0x1000u + i * 0x100u;
		assert(reuse.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,
			base,base,base + 0x80u));
		assert(reuse.pass1(ev(0x5037005c),0x3000,0x4e71));
		assert(reuse.emission_start(ev(0x50370180)));
		assert(reuse.source(ev(0x503701b8),0x3000,0x4e71,base + 0x0cu));
		assert(reuse.close(ev(0x503701dc),NsIjit68kOwner::TERMINAL_SOURCE,base + 0x1cu));
		assert(reuse.cache_publish(ev(0x50370208)) && reuse.cache_publish(ev(0x50370228)));
		assert(reuse.commit(ev(0x50377d70),base));
		assert(reuse.commit(ev(0x50377d74),0x3002));
		assert(reuse.commit(ev(0x50377d8c),base + 0x20u));
		assert(reuse.confirm_publication(base,0x3002,base + 0x20u));
		assert(reuse.seal(3,4));
	}
	assert(reuse.block_count() == NsIjit68kOwner::kMaxBlocks);
	reuse.evict(0x1000,0x1020);
	assert(reuse.open(ev(0x50377d58),0x3002,0x2000,0x1f00,0x2100,
		0x5000,0x5000,0x5080));
	assert(reuse.pass1(ev(0x5037005c),0x3000,0x4e71));
	assert(reuse.emission_start(ev(0x50370180)));
	assert(reuse.source(ev(0x503701b8),0x3000,0x4e71,0x500c));
	assert(reuse.close(ev(0x503701dc),NsIjit68kOwner::TERMINAL_SOURCE,0x501c));
	assert(reuse.cache_publish(ev(0x50370208)) && reuse.cache_publish(ev(0x50370228)));
	assert(reuse.commit(ev(0x50377d70),0x5000));
	assert(reuse.commit(ev(0x50377d74),0x3002));
	assert(reuse.commit(ev(0x50377d8c),0x5020));
	assert(reuse.confirm_publication(0x5000,0x3002,0x5020));
	assert(reuse.seal(3,4));
	assert(reuse.block_count() == NsIjit68kOwner::kMaxBlocks);

	owner.full_reset();
	assert(owner.block_count() == 0);
	return 0;
}
