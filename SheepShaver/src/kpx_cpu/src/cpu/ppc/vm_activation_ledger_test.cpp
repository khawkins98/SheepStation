#include "vm_activation_ledger.h"
#include <cassert>

static void arm(NsVmActivationLedger &l, uint32_t token = 1)
{
	assert(l.start(0x1000, 0x8000, 0x2000));
	assert(l.bind_dispatch_owner(token, l.generation));
	assert(l.dispatch_entry(token, 0,
	    NsVmActivationLedger::kV0227DispatchEntryPc,
	    NsVmActivationLedger::kV0227DispatchEntryOpcode,
	    NsVmActivationLedger::kV0227DispatchEntryOpcode,
	    0x7000, 0x6806da60, 0x3000, 0x4000));
}

static void bind(NsVmActivationLedger &l, uint32_t token = 1)
{
	assert(l.start(0x1000, 0x8000, 0x2000));
	assert(l.bind_dispatch_owner(token, l.generation));
}

static void path(NsVmActivationLedger &l, uint32_t token = 1)
{
	for (unsigned i = 0; i < NsVmActivationLedger::kDispatchLandmarkCount; ++i)
		assert(l.dispatch_landmark(token,
		    NsVmActivationLedger::DispatchLandmarkPc(i),
		    NsVmActivationLedger::DispatchLandmarkOpcode(i)));
}

int main()
{
	NsVmActivationLedger gate = {};
	assert(!gate.dispatch_block_needs_exact(1, 0x00f18640, 1));
	bind(gate);
	assert(gate.expected_dispatch_pc(1) == 0x00f18640);
	assert(gate.dispatch_block_needs_exact(1, 0x00f1863c, 2));
	assert(!gate.dispatch_block_needs_exact(1, 0x00f18644, 1));
	assert(gate.dispatch_entry(1, 0, 0x00f18640,
	    NsVmActivationLedger::kV0227DispatchEntryOpcode,
	    NsVmActivationLedger::kV0227DispatchEntryOpcode,
	    0x7000, 0x6806da60, 0x3000, 0x4000));
	assert(gate.expected_dispatch_pc(1) == NsVmActivationLedger::DispatchLandmarkPc(0));
	/* A second delivery of the old route is no longer eligible. The shared seam
	 * ignores it instead of presenting it as an out-of-order ledger transition. */
	assert(!gate.dispatch_block_needs_exact(1, 0x00f18640, 1));
	assert(gate.dispatch_block_needs_exact(1,
	    NsVmActivationLedger::DispatchLandmarkPc(0), 1));
	assert(gate.expected_dispatch_pc(1) == NsVmActivationLedger::DispatchLandmarkPc(0));
	assert(gate.final_fork_needs_exact(1, NsVmActivationLedger::kV0227FinalForkPc));
	assert(gate.dispatch_block_needs_exact(1,
	    NsVmActivationLedger::kV0227FinalForkPc - 4, 2));
	assert(!gate.final_fork_needs_exact(1, NsVmActivationLedger::kV0227FinalForkPc + 4));
	assert(gate.final_fork_begin(1, NsVmActivationLedger::kV0227FinalForkPc,
	    NsVmActivationLedger::kV0227FinalForkOpcode,
	    0x475, 0x100, 0x80000000, 6));
	assert(gate.final_fork_pending && !gate.final_fork_completed);
	assert(gate.final_fork_r9 == 0x475 && gate.final_fork_r6 == 0x100 &&
	       gate.final_fork_cr0 == 0x80000000 && gate.final_fork_r3 == 6);
	/* The diagnostic fork never consumes or advances the bridge FSM. */
	assert(gate.expected_dispatch_pc(1) == NsVmActivationLedger::DispatchLandmarkPc(0));
	assert(!gate.final_fork_needs_exact(1, NsVmActivationLedger::kV0227FinalForkPc));
	assert(gate.final_fork_needs_exact(1, NsVmActivationLedger::kV0227FinalForkSuccessPc));
	assert(gate.final_fork_needs_exact(1, NsVmActivationLedger::kV0227FinalForkErrorPc));
	assert(gate.dispatch_block_needs_exact(1,
	    NsVmActivationLedger::kV0227FinalForkSuccessPc, 1));
	assert(gate.dispatch_block_needs_exact(1,
	    NsVmActivationLedger::kV0227FinalForkErrorPc, 1));
	assert(gate.final_fork_resolve(1, NsVmActivationLedger::kV0227FinalForkSuccessPc,
	    NsVmActivationLedger::kV0227FinalForkSuccessOpcode));
	assert(gate.final_fork_completed && gate.final_fork_success && !gate.final_fork_failed);
	assert(gate.expected_dispatch_pc(1) == NsVmActivationLedger::DispatchLandmarkPc(0));
	assert(gate.dispatch_landmark(1, NsVmActivationLedger::DispatchLandmarkPc(0),
	    NsVmActivationLedger::DispatchLandmarkOpcode(0)));
	assert(gate.expected_dispatch_pc(1) == NsVmActivationLedger::DispatchLandmarkPc(1));
	/* Cross-route duplicates are stale after completion, not failures. */
	assert(!gate.final_fork_resolve(1, NsVmActivationLedger::kV0227FinalForkSuccessPc,
	    NsVmActivationLedger::kV0227FinalForkSuccessOpcode));
	assert(!gate.final_fork_failed);

	NsVmActivationLedger fork_error = {};
	arm(fork_error);
	assert(fork_error.final_fork_begin(1, NsVmActivationLedger::kV0227FinalForkPc,
	    NsVmActivationLedger::kV0227FinalForkOpcode, 1, 2, 3, 6));
	assert(fork_error.final_fork_resolve(1, NsVmActivationLedger::kV0227FinalForkErrorPc,
	    NsVmActivationLedger::kV0227FinalForkErrorOpcode));
	assert(fork_error.final_fork_completed && !fork_error.final_fork_success);
	assert(fork_error.expected_dispatch_pc(1) == NsVmActivationLedger::DispatchLandmarkPc(0));
	NsVmActivationLedger gate_off = {};
	assert(!gate_off.final_fork_needs_exact(0, NsVmActivationLedger::kV0227FinalForkPc));
	assert(!gate_off.dispatch_block_needs_exact(0,
	    NsVmActivationLedger::kV0227FinalForkPc, 1));

	NsVmActivationLedger fork_bad = {};
	bind(fork_bad);
	/* A successor before authenticated dispatch/fork ownership is stale/inert. */
	assert(!fork_bad.final_fork_resolve(1, NsVmActivationLedger::kV0227FinalForkSuccessPc,
	    NsVmActivationLedger::kV0227FinalForkSuccessOpcode));
	assert(!fork_bad.final_fork_failed);
	assert(fork_bad.dispatch_entry(1, 0, NsVmActivationLedger::kV0227DispatchEntryPc,
	    NsVmActivationLedger::kV0227DispatchEntryOpcode,
	    NsVmActivationLedger::kV0227DispatchEntryOpcode,
	    0x7000, 0x6806da60, 0x3000, 0x4000));
	assert(!fork_bad.final_fork_begin(1, NsVmActivationLedger::kV0227FinalForkPc,
	    0xdeadbeef, 1, 2, 3, 6));
	assert(fork_bad.final_fork_failed && !fork_bad.failed_closed);

	fork_bad.reset(); arm(fork_bad);
	assert(fork_bad.final_fork_begin(1, NsVmActivationLedger::kV0227FinalForkPc,
	    NsVmActivationLedger::kV0227FinalForkOpcode, 1, 2, 3, 6));
	assert(!fork_bad.final_fork_resolve(1, 0x00f18a7cu, 0x60000000u));
	assert(fork_bad.final_fork_failed && !fork_bad.failed_closed);

	NsVmActivationLedger l = {};
	arm(l); path(l);
	assert(l.dispatch_retire(1, 0x6806da60, 0x7000, NsVmActivationLedger::kV0227DispatchContinuationOpcode, 0x55));
	assert(l.dispatch_completed && l.dispatch_token == 0);
	assert(l.rows[l.count - 1].value0 == 0x55);

	/* A stable corrupt live word must not authenticate itself. */
	NsVmActivationLedger bad = {};
	assert(bad.start(1, 2, 3));
	assert(bad.bind_dispatch_owner(1, bad.generation));
	assert(!bad.dispatch_entry(1, 0,
	    NsVmActivationLedger::kV0227DispatchEntryPc, 0xdeadbeefu,
	    0xdeadbeefu, 8, 12, 5, 6));
	assert(bad.failed_closed);
	bad.reset();
	assert(bad.start(1, 2, 3));
	assert(bad.bind_dispatch_owner(1, bad.generation));
	assert(!bad.dispatch_entry(1, 0,
	    NsVmActivationLedger::kV0227DispatchEntryPc,
	    NsVmActivationLedger::kV0227DispatchEntryOpcode,
	    NsVmActivationLedger::kV0227DispatchEntryOpcode,
	    8, 0x6806da64, 5, 6));
	assert(bad.failed_closed); // aligned but non-admitted r10 cannot own retirement

	/* Broad C5 latch state is deliberately absent from pollable(): authority
	 * remains live until the exact saved continuation retires it. */
	bad.reset(); arm(bad);
	bool broad_c5_latch = false;
	(void)broad_c5_latch;
	assert(bad.pollable(1));
	path(bad);
	assert(bad.dispatch_retire(1, 0x6806da60, 0x7000, NsVmActivationLedger::kV0227DispatchContinuationOpcode, 0));
	assert(!bad.pollable(1));

	bad.reset(); arm(bad);
	assert(!bad.dispatch_landmark(1,
	    NsVmActivationLedger::DispatchLandmarkPc(1),
	    NsVmActivationLedger::DispatchLandmarkOpcode(1)));
	assert(bad.failed_closed);

	bad.reset(); arm(bad); path(bad);
	assert(!bad.dispatch_retire(1, 0x6806da64, 0x7000, NsVmActivationLedger::kV0227DispatchContinuationOpcode, 0));
	assert(bad.failed_closed);
	bad.reset(); arm(bad); path(bad);
	assert(!bad.dispatch_retire(1, 0x6806da60, 0x7000, 0xdeadbeefu, 0));
	assert(bad.failed_closed); // exact PC with corrupt stable word cannot retire

	bad.reset();
	assert(bad.start(1, 2, 3));
	assert(!bad.bind_dispatch_owner(1, bad.generation + 1));
	assert(bad.failed_closed);

	bad.reset(); arm(bad); path(bad);
	assert(bad.dispatch_retire(1, 0x6806da60, 0x7000, NsVmActivationLedger::kV0227DispatchContinuationOpcode, 0));
	assert(!bad.bind_dispatch_owner(1, bad.generation));
	assert(bad.failed_closed);

	NsVmActivationLedger full = {};
	assert(full.start(1, 2, 3));
	for (unsigned i = 1; i < NsVmActivationLedger::kCapacity; ++i)
		assert(full.edge(NS_VM_ACT_CAPABILITY_RESULT, i, 2));
	assert(!full.edge(NS_VM_ACT_CAPABILITY_RESULT, 99, 2));
	const unsigned frozen_drops = full.dropped;
	assert(!full.edge(NS_VM_ACT_CAPABILITY_RESULT, 100, 2));
	assert(full.dropped == frozen_drops && full.failed_closed);
	return 0;
}
