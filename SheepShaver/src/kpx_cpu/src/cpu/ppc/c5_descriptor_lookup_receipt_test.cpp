#include "c5_descriptor_lookup_receipt.h"

#include <assert.h>

static NsC5DescriptorLookupReceipt primary()
{
	NsC5DescriptorLookupReceipt r;
	assert(r.prepare(0x1004, 0x2000, 0x3456, 0x3456,
	                 0x1280, 0x1284, 0x0dc2, 0x12be));
	assert(r.stage == NsC5DescriptorLookupReceipt::PREPARED);
	assert(r.preparations == 1 && r.calls == 0 && r.entries == 0);
	return r;
}

int main()
{
	/* Merely reaching the JSR boundary authenticates the push, not the call. */
	NsC5DescriptorLookupReceipt detour = primary();
	assert(detour.accept_call_boundary(0x1280, 0x1000, 0x2000,
	                                   0x3456, 0x3456));
	assert(detour.stage == NsC5DescriptorLookupReceipt::PREPARED);
	assert(detour.calls == 0 && detour.entries == 0);

	NsC5DescriptorLookupReceipt r = primary();
	assert(!r.accept_call_boundary(0x1280, 0x1000, 0x2000, 0x9999, 0x3456));
	assert(!r.accept_entry(0x0dc2, 0x0ffc, 0x1284, 0x2000, 0x9999, 0x3456));
	assert(r.stage == NsC5DescriptorLookupReceipt::PREPARED && r.calls == 0);
	assert(r.accept_entry(0x0dc2, 0x0ffc, 0x1284, 0x2000, 0x3456, 0x3456));
	assert(r.calls == 1 && r.entries == 1);
	assert(!r.accept_return(0x1284, 0x1000, 0x2000, 0x9999));
	assert(r.accept_return(0x1284, 0x1000, 0x2000, 0x3456));
	assert(r.returns == 1 && r.hidden_returns == 0);

	NsC5DescriptorLookupReceipt hidden = primary();
	assert(hidden.accept_entry(0x0dc2, 0x0ffc, 0x1284,
	                           0x2000, 0x3456, 0x3456));
	assert(!hidden.accept_hidden_return(0x12bc, 0x1000, 0x2000, 0x3456));
	assert(!hidden.accept_hidden_return(0x12be, 0x1004, 0x2000, 0x3456));
	assert(!hidden.accept_hidden_return(0x12be, 0x1000, 0x2000, 0x9999));
	assert(hidden.accept_hidden_return(0x12be, 0x1000, 0x2000, 0x3456));
	assert(hidden.returns == 1 && hidden.hidden_returns == 1);
	assert(!hidden.accept_hidden_return(0x12be, 0x1000, 0x2000, 0x3456));
	assert(hidden.returns == 1);

	NsC5DescriptorLookupReceipt replay = primary();
	assert(!replay.prepare(0x3004, 0x4000, 0x5555, 0x5555,
	                       0x1280, 0x1284, 0x0dc2, 0x12be));
	assert(replay.pre_push_sp == 0x1004 && replay.preparations == 1 &&
	       replay.calls == 0 && replay.rejects == 1);

	NsC5DescriptorLookupReceipt underflow;
	assert(!underflow.prepare(3, 1, 2, 2, 0x1280, 0x1284, 0x0dc2, 0x12be));
	assert(underflow.stage == NsC5DescriptorLookupReceipt::IDLE);

	NsC5DescriptorLookupReceipt bad_sp = primary();
	assert(!bad_sp.accept_entry(0x0dc2, 0xfffffffcu, 0x1284,
	                            0x2000, 0x3456, 0x3456));
	assert(bad_sp.calls == 0 && bad_sp.stage == NsC5DescriptorLookupReceipt::PREPARED);

	NsC5DescriptorLookupReceipt nested = primary();
	assert(nested.arm_other(0x5000, 0x6000, 0x7777, 0, 0x7032));
	assert(!nested.accept_entry(0x0dc2, 0x4ffc, 0x7032,
	                            0x6000, 0x7777, 0));
	assert(nested.other_entries == 1 && nested.other_rejects == 0);
	assert(nested.accept_other_return(0x7032, 0x5000, 0x6000, 0x7777));
	assert(nested.other_returns == 1 && nested.other_rejects == 0);
	assert(nested.stage == NsC5DescriptorLookupReceipt::PREPARED && nested.calls == 0);

	NsC5DescriptorLookupReceipt malformed = primary();
	assert(malformed.arm_other(0x5000, 0x6000, 0x7777, 0, 0x7032));
	assert(!malformed.arm_other(0x5100, 0x6100, 0x8888, 1, 0x7032));
	assert(!malformed.accept_entry(0x0dc2, 0x4ffc, 0x7032,
	                               0x6000, 0x7777, 1));
	assert(malformed.other_rejects == 2);
	assert(!malformed.accept_other_return(0x7032, 0x5000, 0x6000, 0x7777));
	assert(malformed.other_rejects == 3);

	NsC5DescriptorLookupReceipt bad = primary();
	assert(!bad.accept_entry(0x0dc2, 0x0ffc, 0x9999,
	                         0x2000, 0x3456, 0x3456));
	assert(!bad.accept_entry(0x0dc2, 0x0ffc, 0x1284,
	                         0x2000, 0x3456, 0x9999));
	assert(!bad.accept_return(0x1284, 0x1000, 0x2000, 0x3456));
	assert(bad.calls == 0 && bad.returns == 0);
	return 0;
}
