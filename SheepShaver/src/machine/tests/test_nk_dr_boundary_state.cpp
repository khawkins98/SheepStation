/*
 * Pure contract tests for the observer-only NanoKernel/DR boundary state.
 *
 * Nothing here links a CPU, MMU, VM, JIT, or host-memory implementation, and
 * nothing here proves boot progress, stack authority, address authority, or
 * translation authority. Replaying a #1053 fixture proves only that the state
 * machine accepts an ordering that was actually observed.
 */
#include "nk_dr_boundary_state.hpp"
#include "test_nk_dr_boundary_fixtures.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>

using namespace newsheep::nkdr;

static unsigned checks = 0;
#define CHECK(condition) do { assert(condition); ++checks; } while (0)

// ------------------------------------------------- compile-time no-conversion

static_assert(static_cast<unsigned>(BoundaryStatus::Ok) != 0,
	"a zero-initialized status must never mean success");
static_assert(static_cast<unsigned>(FrameKind::Invalid) == 0,
	"unknown frame kind must be the zero value");
static_assert(static_cast<unsigned>(StreamRealm::Unknown) == 0,
	"unknown realm must be the zero value");
static_assert(static_cast<unsigned>(ClaimState::Unknown) == 0,
	"unknown claim state must be the zero value");
static_assert(static_cast<unsigned>(TxnPhase::Invalid) == 0,
	"unknown transaction phase must be the zero value");
static_assert(static_cast<unsigned>(TxnEffect::Invalid) == 0,
	"unknown transaction effect must be the zero value");

static_assert(!std::is_constructible<FrameId, uint32_t>::value,
	"raw integers must not construct a frame identity");
static_assert(!std::is_constructible<TxnId, uint32_t>::value,
	"raw integers must not construct a transaction identity");
static_assert(!std::is_convertible<FrameId, uint32_t>::value,
	"a frame identity must not decay to a raw integer");
static_assert(!std::is_convertible<FrameId, TxnId>::value,
	"identities must not cross their tag");
static_assert(!std::is_convertible<TxnId, FrameId>::value,
	"identities must not cross their tag");
static_assert(!std::is_convertible<FrameId, OwnerId>::value,
	"identities must not cross their tag");
static_assert(!std::is_convertible<OwnerId, ProducerId>::value,
	"identities must not cross their tag");
static_assert(!std::is_convertible<FrameId, bool>::value,
	"an identity must not be usable as an authority boolean");

static_assert(!std::is_convertible<StackRef, StreamRef>::value,
	"a stack claim must not stand in for a stream claim");
static_assert(!std::is_convertible<StackRef, TargetRef>::value,
	"a stack claim must not stand in for a target claim");
static_assert(!std::is_convertible<TargetRef, ReturnRef>::value,
	"a target claim must not stand in for a return claim");
static_assert(!std::is_convertible<StreamRef, StackRef>::value,
	"a stream claim must not stand in for a stack claim");
static_assert(!std::is_constructible<StackRef, uint32_t>::value,
	"raw integers must not construct an observer reference");
/*
 * Convertibility assertions cannot catch the regression that actually matters
 * here -- someone adding a NAMED accessor such as uint32_t address() const, or
 * a setter that promotes Unknown to Known. That property is pinned by
 * tools/test_nk_dr_boundary_state_scope.py, which fixes the exact public
 * surface of TypedRef and NkDrBoundaryState.
 */

static_assert(std::is_trivially_copyable<StackRef>::value,
	"observer references must remain inert data");
static_assert(std::is_trivially_copyable<ContextFrame>::value,
	"frames must remain inert data");
static_assert(std::is_trivially_copyable<BoundaryTxn>::value,
	"transactions must remain inert data");
static_assert(std::is_trivially_copyable<BoundarySnapshot>::value,
	"snapshots must remain inert data");
static_assert(std::is_standard_layout<ContextFrame>::value,
	"frames must remain layout-simple");

// ------------------------------------------------------------------ helpers

static ProducerId producer(uint32_t v) { return ProducerId::from_producer(v); }
static OwnerId owner(uint32_t v) { return OwnerId::from_producer(v); }
static FrameId frame_id(uint32_t v) { return FrameId::from_producer(v); }

static StreamRef known_stream(uint32_t p, uint32_t o, uint64_t g)
{
	return StreamRef::known(StreamRealm::Effective, RefEncoding::RealmNative,
	                        producer(p), owner(o), g);
}

static TargetRef known_target(uint32_t p, uint32_t o, uint64_t g)
{
	return TargetRef::known(StreamRealm::Effective, RefEncoding::RealmNative,
	                        producer(p), owner(o), g);
}

static ReturnRef known_return(uint32_t p, uint32_t o, uint64_t g)
{
	return ReturnRef::known(StreamRealm::Effective, RefEncoding::RealmNative,
	                        producer(p), owner(o), g);
}

static StackRef known_stack(uint32_t p, uint32_t o, uint64_t g)
{
	return StackRef::known(StreamRealm::DrPrivate, RefEncoding::RealmNative,
	                       producer(p), owner(o), g);
}

static FrameClaim make_claim(uint32_t id, uint32_t owner_value)
{
	FrameClaim claim;
	claim.id = frame_id(id);
	claim.owner = owner(owner_value);
	claim.producer_generation = 0x2700u + id;
	claim.current_stream = known_stream(10 + id, owner_value, 0x100 + id);
	claim.parent_stream = known_stream(11 + id, owner_value, 0x200 + id);
	claim.target = known_target(12 + id, owner_value, 0x300 + id);
	claim.return_ref = known_return(13 + id, owner_value, 0x400 + id);
	claim.stack = known_stack(14 + id, owner_value, 0x500 + id);
	return claim;
}

static void init_root(NkDrBoundaryState &state)
{
	FrameClaim root = make_claim(1, 100);
	CHECK(state.initialize(root) == BoundaryStatus::Ok);
	CHECK(state.initialized());
	CHECK(state.root().kind == FrameKind::Root68k);
	CHECK(state.depth() == 0);
	CHECK(state.generation() == 1);
}

/* Assert a rejected operation left the complete state byte-identical. */
class UnchangedGuard {
public:
	explicit UnchangedGuard(const NkDrBoundaryState &state)
		: state_(state), before_(state.snapshot()) { }

	void assert_unchanged() const
	{
		const BoundarySnapshot after = state_.snapshot();
		CHECK(snapshot_fields_equal(before_, after));
		CHECK(snapshot_bytes_equal(before_, after));
	}

private:
	const NkDrBoundaryState &state_;
	BoundarySnapshot before_;
};

#define REJECTS(state, expr, expected) do { \
		UnchangedGuard guard__(state); \
		CHECK((expr) == (expected)); \
		guard__.assert_unchanged(); \
	} while (0)

/* Drive one push family from staging to a committed frame. */
static FrameId commit_push(NkDrBoundaryState &state, BoundaryStatus (NkDrBoundaryState::*stage)(
		const FrameClaim &, TxnId *), const FrameClaim &claim, FrameKind expect_kind)
{
	TxnId id;
	CHECK((state.*stage)(claim, &id) == BoundaryStatus::Ok);
	CHECK(state.validate(id) == BoundaryStatus::Ok);
	CHECK(state.mark_operated(id) == BoundaryStatus::Ok);
	BoundaryReceipt receipt;
	CHECK(state.commit(id, &receipt) == BoundaryStatus::Ok);
	CHECK(receipt.phase == TxnPhase::Committed);
	CHECK(receipt.effect == TxnEffect::PushFrame);
	CHECK(receipt.frame_kind == expect_kind);
	CHECK(!state.has_pending());
	return receipt.frame;
}

static void commit_pop(NkDrBoundaryState &state, FrameId top, FrameKind kind,
                       uint32_t expected_depth_after)
{
	TxnId id;
	CHECK(state.stage_return(top, kind, known_return(90, 91, 0x900), &id) ==
	      BoundaryStatus::Ok);
	CHECK(state.validate(id) == BoundaryStatus::Ok);
	CHECK(state.mark_operated(id) == BoundaryStatus::Ok);
	BoundaryReceipt receipt;
	CHECK(state.commit(id, &receipt) == BoundaryStatus::Ok);
	CHECK(receipt.effect == TxnEffect::PopFrame);
	CHECK(receipt.frame == top);
	CHECK(receipt.depth_after == expected_depth_after);
}

static void test_producer_generation_contract(void)
{
	NkDrBoundaryState a;
	NkDrBoundaryState b;
	init_root(a);
	init_root(b);

	FrameClaim first = make_claim(2, 200);
	FrameClaim next_incarnation = first;
	next_incarnation.producer_generation++;
	commit_push(a, &NkDrBoundaryState::stage_control_transfer, first,
	            FrameKind::Call68k);
	commit_push(b, &NkDrBoundaryState::stage_control_transfer, next_incarnation,
	            FrameKind::Call68k);

	CHECK(a.top().producer_generation == first.producer_generation);
	CHECK(b.top().producer_generation == next_incarnation.producer_generation);
	CHECK(!snapshot_fields_equal(a.snapshot(), b.snapshot()));
	CHECK(!snapshot_bytes_equal(a.snapshot(), b.snapshot()));

	NkDrBoundaryState without_stack;
	init_root(without_stack);
	FrameClaim same_generation = first;
	same_generation.stack = StackRef::unknown();
	const FrameId frame = commit_push(without_stack,
		&NkDrBoundaryState::stage_control_transfer, same_generation,
		FrameKind::Call68k);
	StackRef sentinel = known_stack(9, 9, 9);
	/* Matching this scalar cannot mint a translated reference: authority is
	   still the complete authenticated StackRef claim. */
	CHECK(without_stack.top().producer_generation == first.producer_generation);
	CHECK(without_stack.stack_authority(frame, &sentinel) ==
	      BoundaryStatus::StackOwnershipUnknown);
	CHECK(sentinel.same_claim(known_stack(9, 9, 9)));
}

// -------------------------------------------------------- reference contract

static void test_reference_claims(void)
{
	const StackRef unknown = StackRef::unknown();
	CHECK(!unknown.is_known());
	CHECK(unknown.realm() == StreamRealm::Unknown);
	CHECK(unknown.encoding() == RefEncoding::Unknown);
	CHECK(StackRef::kind() == RefKind::Stack);
	CHECK(StreamRef::kind() == RefKind::Stream);

	/* Every incomplete claim fails closed to Unknown; there is no path that
	   turns a missing producer, owner, realm, encoding, or generation into a
	   Known reference. This is the #1006 d7b4 rule in type form. */
	CHECK(!StackRef::known(StreamRealm::Unknown, RefEncoding::RealmNative,
	                       producer(1), owner(1), 5).is_known());
	CHECK(!StackRef::known(StreamRealm::MachinePhysical, RefEncoding::Unknown,
	                       producer(1), owner(1), 5).is_known());
	CHECK(!StackRef::known(StreamRealm::MachinePhysical, RefEncoding::RealmNative,
	                       ProducerId(), owner(1), 5).is_known());
	CHECK(!StackRef::known(StreamRealm::MachinePhysical, RefEncoding::RealmNative,
	                       producer(1), OwnerId(), 5).is_known());
	CHECK(!StackRef::known(StreamRealm::MachinePhysical, RefEncoding::RealmNative,
	                       producer(1), owner(1), 0).is_known());

	const StackRef known = known_stack(7, 8, 9);
	CHECK(known.is_known());
	CHECK(known.producer() == producer(7));
	CHECK(known.owner() == owner(8));
	CHECK(known.generation() == 9);
	CHECK(known.same_claim(known_stack(7, 8, 9)));
	CHECK(!known.same_claim(known_stack(7, 8, 10)));
	CHECK(!known.same_claim(unknown));
}

static void test_default_state_is_empty(void)
{
	NkDrBoundaryState state;
	CHECK(!state.initialized());
	CHECK(state.depth() == 0);
	CHECK(state.generation() == 0);
	CHECK(!state.has_pending());
	CHECK(state.root().kind == FrameKind::Invalid);
	CHECK(state.frame_at(0) == 0);

	TxnId id;
	REJECTS(state, state.stage_control_transfer(make_claim(2, 100), &id),
	        BoundaryStatus::NotInitialized);
	REJECTS(state, state.validate(id), BoundaryStatus::NotInitialized);
	REJECTS(state, state.mark_operated(id), BoundaryStatus::NotInitialized);
	BoundaryReceipt receipt;
	REJECTS(state, state.commit(id, &receipt), BoundaryStatus::NotInitialized);
	REJECTS(state, state.abort_pending(id), BoundaryStatus::NotInitialized);

	/* An incomplete root claim never initializes the observer. */
	FrameClaim bad;
	REJECTS(state, state.initialize(bad), BoundaryStatus::InvalidClaim);
	/* An unestablished root stack is admitted and carried as Unknown; the
	   refusal happens at the point of use, not at admission. */
	NkDrBoundaryState rootless;
	FrameClaim no_stack = make_claim(1, 100);
	no_stack.stack = StackRef::unknown();
	CHECK(rootless.initialize(no_stack) == BoundaryStatus::Ok);
	StackRef leaked = known_stack(1, 1, 1);
	CHECK(rootless.stack_authority(rootless.root().id, &leaked) ==
	      BoundaryStatus::StackOwnershipUnknown);
	/* The out-param must be untouched on refusal. */
	CHECK(leaked.same_claim(known_stack(1, 1, 1)));

	init_root(state);
	REJECTS(state, state.initialize(make_claim(1, 100)),
	        BoundaryStatus::AlreadyInitialized);
}

// -------------------------------------------------------- valid lifecycles

static void test_nested_lifecycle(void)
{
	NkDrBoundaryState state;
	init_root(state);

	const FrameId call = commit_push(state, &NkDrBoundaryState::stage_control_transfer,
	                                 make_claim(2, 200), FrameKind::Call68k);
	CHECK(state.depth() == 1);
	CHECK(state.generation() == 2);
	CHECK(state.top().id == call);
	CHECK(state.top().parent == state.root().id);
	CHECK(state.top().parent_generation == 1);
	CHECK(state.top().committed_by.valid());
	CHECK(state.frame_at(0) != 0 && state.frame_at(0)->id == call);
	CHECK(state.frame_at(1) == 0);

	const FrameId exc = commit_push(state, &NkDrBoundaryState::stage_exception,
	                                make_claim(3, 300), FrameKind::Exception68k);
	CHECK(state.depth() == 2);
	CHECK(state.top().parent == call);
	CHECK(state.top().parent_generation == 2);

	TxnId mm;
	CHECK(state.stage_mixed_mode_enter(FrameKind::NativeExcursion, make_claim(4, 400),
	                                   &mm) == BoundaryStatus::Ok);
	CHECK(state.validate(mm) == BoundaryStatus::Ok);
	CHECK(state.mark_operated(mm) == BoundaryStatus::Ok);
	BoundaryReceipt mm_receipt;
	CHECK(state.commit(mm, &mm_receipt) == BoundaryStatus::Ok);
	CHECK(mm_receipt.frame_kind == FrameKind::NativeExcursion);
	CHECK(mm_receipt.family == TxnFamily::MixedMode);
	CHECK(mm_receipt.direction == TxnDirection::Enter);
	CHECK(state.depth() == 3);

	TxnId mm_exit;
	CHECK(state.stage_mixed_mode_exit(mm_receipt.frame, FrameKind::NativeExcursion,
	                                  known_return(60, 61, 0x600), &mm_exit) ==
	      BoundaryStatus::Ok);
	CHECK(state.validate(mm_exit) == BoundaryStatus::Ok);
	CHECK(state.mark_operated(mm_exit) == BoundaryStatus::Ok);
	BoundaryReceipt mm_exit_receipt;
	CHECK(state.commit(mm_exit, &mm_exit_receipt) == BoundaryStatus::Ok);
	CHECK(mm_exit_receipt.direction == TxnDirection::Exit);
	CHECK(state.depth() == 2);

	commit_pop(state, exc, FrameKind::Exception68k, 1);
	commit_pop(state, call, FrameKind::Call68k, 0);
	CHECK(state.depth() == 0);
	CHECK(state.top().id == state.root().id);
	/* Six commits over a root generation of 1. */
	CHECK(state.generation() == 7);
}

static void test_host_reentry_and_context_switch(void)
{
	NkDrBoundaryState state;
	init_root(state);

	const FrameId host = commit_push(state, &NkDrBoundaryState::stage_host_reentry_enter,
	                                 make_claim(2, 200), FrameKind::HostReentry);
	CHECK(state.depth() == 1);

	/* A context save/restore carries frame identity without changing depth. */
	TxnId save;
	CHECK(state.stage_context_switch_save(host, FrameKind::HostReentry, &save) ==
	      BoundaryStatus::Ok);
	CHECK(state.pending().effect == TxnEffect::PreserveFrame);
	CHECK(state.pending().direction == TxnDirection::Enter);
	CHECK(state.validate(save) == BoundaryStatus::Ok);
	CHECK(state.mark_operated(save) == BoundaryStatus::Ok);
	BoundaryReceipt save_receipt;
	CHECK(state.commit(save, &save_receipt) == BoundaryStatus::Ok);
	CHECK(save_receipt.effect == TxnEffect::PreserveFrame);
	CHECK(save_receipt.depth_after == 1);

	TxnId restore;
	CHECK(state.stage_context_switch_restore(host, FrameKind::HostReentry, &restore) ==
	      BoundaryStatus::Ok);
	CHECK(state.pending().direction == TxnDirection::Exit);
	CHECK(state.validate(restore) == BoundaryStatus::Ok);
	CHECK(state.mark_operated(restore) == BoundaryStatus::Ok);
	BoundaryReceipt restore_receipt;
	CHECK(state.commit(restore, &restore_receipt) == BoundaryStatus::Ok);
	CHECK(state.depth() == 1);

	TxnId host_exit;
	CHECK(state.stage_host_reentry_exit(host, known_return(70, 71, 0x700), &host_exit) ==
	      BoundaryStatus::Ok);
	CHECK(state.validate(host_exit) == BoundaryStatus::Ok);
	CHECK(state.mark_operated(host_exit) == BoundaryStatus::Ok);
	BoundaryReceipt exit_receipt;
	CHECK(state.commit(host_exit, &exit_receipt) == BoundaryStatus::Ok);
	CHECK(state.depth() == 0);
}

// ------------------------------------------------------------- fail closed

static void test_push_rejections(void)
{
	NkDrBoundaryState state;
	init_root(state);
	TxnId id;

	FrameClaim empty;
	REJECTS(state, state.stage_control_transfer(empty, &id), BoundaryStatus::InvalidClaim);

	FrameClaim no_target = make_claim(2, 200);
	no_target.target = TargetRef::unknown();
	REJECTS(state, state.stage_control_transfer(no_target, &id), BoundaryStatus::InvalidClaim);

	FrameClaim no_return = make_claim(2, 200);
	no_return.return_ref = ReturnRef::unknown();
	REJECTS(state, state.stage_control_transfer(no_return, &id), BoundaryStatus::InvalidClaim);

	FrameClaim no_gen = make_claim(2, 200);
	no_gen.producer_generation = 0;
	REJECTS(state, state.stage_control_transfer(no_gen, &id), BoundaryStatus::InvalidClaim);

	/* An unresolved stack bank no longer blocks the lifetime; it is carried
	   Unknown and refused at use. */
	FrameClaim no_stack = make_claim(2, 200);
	no_stack.stack = StackRef::unknown();
	CHECK(state.stage_exception(no_stack, &id) == BoundaryStatus::Ok);
	CHECK(state.abort_pending(id) == BoundaryStatus::Ok);

	FrameClaim self_parent = make_claim(1, 200);
	REJECTS(state, state.stage_control_transfer(self_parent, &id),
	        BoundaryStatus::SelfParent);

	REJECTS(state, state.stage_mixed_mode_enter(FrameKind::Call68k, make_claim(2, 200), &id),
	        BoundaryStatus::InvalidFrameKind);
	REJECTS(state, state.stage_mixed_mode_enter(FrameKind::Invalid, make_claim(2, 200), &id),
	        BoundaryStatus::InvalidFrameKind);
	REJECTS(state, state.stage_mixed_mode_enter(FrameKind::Root68k, make_claim(2, 200), &id),
	        BoundaryStatus::InvalidFrameKind);
	REJECTS(state, state.stage_control_transfer(make_claim(2, 200), 0),
	        BoundaryStatus::InvalidClaim);

	const FrameId call = commit_push(state, &NkDrBoundaryState::stage_control_transfer,
	                                 make_claim(2, 200), FrameKind::Call68k);
	CHECK(call == frame_id(2));
	/* Reusing the top's own identity is self-parenting, not a plain duplicate. */
	REJECTS(state, state.stage_control_transfer(make_claim(2, 200), &id),
	        BoundaryStatus::SelfParent);
	commit_push(state, &NkDrBoundaryState::stage_exception, make_claim(3, 300),
	            FrameKind::Exception68k);
	/* A live frame below the top may not have its identity reissued. */
	REJECTS(state, state.stage_control_transfer(make_claim(2, 200), &id),
	        BoundaryStatus::DuplicateFrameId);
	FrameClaim root_id_reuse = make_claim(1, 200);
	REJECTS(state, state.stage_control_transfer(root_id_reuse, &id),
	        BoundaryStatus::DuplicateFrameId);
}

static void test_depth_overflow(void)
{
	NkDrBoundaryState state;
	init_root(state);
	for (uint32_t i = 0; i < static_cast<uint32_t>(kMaxBoundaryDepth); ++i) {
		commit_push(state, &NkDrBoundaryState::stage_control_transfer,
		            make_claim(2 + i, 200 + i), FrameKind::Call68k);
	}
	CHECK(state.depth() == static_cast<uint32_t>(kMaxBoundaryDepth));

	TxnId id;
	REJECTS(state, state.stage_control_transfer(make_claim(50, 500), &id),
	        BoundaryStatus::DepthOverflow);

	/* Unwinding restores exactly the LIFO order. */
	for (uint32_t i = kMaxBoundaryDepth; i > 0; --i)
		commit_pop(state, frame_id(1 + i), FrameKind::Call68k, i - 1);
	CHECK(state.depth() == 0);
}

static void test_pop_rejections(void)
{
	NkDrBoundaryState state;
	init_root(state);
	TxnId id;

	REJECTS(state, state.stage_return(frame_id(9), FrameKind::Call68k,
	                                  known_return(1, 1, 1), &id),
	        BoundaryStatus::DepthUnderflow);
	/* The root is not a retirable child frame. */
	REJECTS(state, state.stage_return(state.root().id, FrameKind::Root68k,
	                                  known_return(1, 1, 1), &id),
	        BoundaryStatus::FamilyMismatch);

	const FrameId call = commit_push(state, &NkDrBoundaryState::stage_control_transfer,
	                                 make_claim(2, 200), FrameKind::Call68k);
	const FrameId exc = commit_push(state, &NkDrBoundaryState::stage_exception,
	                                make_claim(3, 300), FrameKind::Exception68k);

	/* Exact-parent, no-depth-borrow: the outer frame cannot retire first. */
	REJECTS(state, state.stage_return(call, FrameKind::Call68k,
	                                  known_return(1, 1, 1), &id),
	        BoundaryStatus::LifoMismatch);
	/* Right frame, wrong kind. */
	REJECTS(state, state.stage_return(exc, FrameKind::Call68k,
	                                  known_return(1, 1, 1), &id),
	        BoundaryStatus::InvalidFrameKind);
	/* Right frame and kind, wrong semantic family. */
	REJECTS(state, state.stage_mixed_mode_exit(exc, FrameKind::Exception68k,
	                                           known_return(1, 1, 1), &id),
	        BoundaryStatus::FamilyMismatch);
	REJECTS(state, state.stage_host_reentry_exit(exc, known_return(1, 1, 1), &id),
	        BoundaryStatus::InvalidFrameKind);
	/* A retirement with no authenticated resumed target cannot stage. */
	REJECTS(state, state.stage_return(exc, FrameKind::Exception68k,
	                                  ReturnRef::unknown(), &id),
	        BoundaryStatus::InvalidClaim);
	REJECTS(state, state.stage_return(FrameId(), FrameKind::Exception68k,
	                                  known_return(1, 1, 1), &id),
	        BoundaryStatus::InvalidClaim);
	REJECTS(state, state.stage_return(exc, FrameKind::Invalid,
	                                  known_return(1, 1, 1), &id),
	        BoundaryStatus::InvalidFrameKind);
}

static void test_one_pending_transaction(void)
{
	NkDrBoundaryState state;
	init_root(state);

	TxnId first;
	CHECK(state.stage_control_transfer(make_claim(2, 200), &first) == BoundaryStatus::Ok);
	CHECK(state.has_pending());
	CHECK(state.pending().phase == TxnPhase::Staged);

	TxnId second;
	/* No unrelated family may consume, clear, borrow, or replace it. */
	REJECTS(state, state.stage_control_transfer(make_claim(3, 300), &second),
	        BoundaryStatus::TransactionAlreadyPending);
	REJECTS(state, state.stage_exception(make_claim(3, 300), &second),
	        BoundaryStatus::TransactionAlreadyPending);
	REJECTS(state, state.stage_return(frame_id(2), FrameKind::Call68k,
	                                  known_return(1, 1, 1), &second),
	        BoundaryStatus::TransactionAlreadyPending);
	REJECTS(state, state.stage_host_reentry_enter(make_claim(3, 300), &second),
	        BoundaryStatus::TransactionAlreadyPending);
	REJECTS(state, state.stage_context_switch_save(state.root().id, FrameKind::Root68k,
	                                               &second),
	        BoundaryStatus::TransactionAlreadyPending);

	/* Aborting drops only the pending transaction. */
	const uint64_t generation_before = state.generation();
	CHECK(state.abort_pending(first) == BoundaryStatus::Ok);
	CHECK(!state.has_pending());
	CHECK(state.depth() == 0);
	CHECK(state.generation() == generation_before);
	REJECTS(state, state.abort_pending(first), BoundaryStatus::NoPendingTransaction);
}

static void test_phase_and_identity_rejections(void)
{
	NkDrBoundaryState state;
	init_root(state);
	BoundaryReceipt receipt;

	TxnId id;
	CHECK(state.stage_control_transfer(make_claim(2, 200), &id) == BoundaryStatus::Ok);
	const TxnId foreign = TxnId::from_producer(id.value() + 41);

	/* A different transaction id can never drive this one. */
	REJECTS(state, state.validate(foreign), BoundaryStatus::UnknownTransactionId);
	REJECTS(state, state.mark_operated(foreign), BoundaryStatus::UnknownTransactionId);
	REJECTS(state, state.commit(foreign, &receipt), BoundaryStatus::UnknownTransactionId);
	REJECTS(state, state.abort_pending(foreign), BoundaryStatus::UnknownTransactionId);

	/* Phase jumps reject: staged cannot operate or commit. */
	REJECTS(state, state.mark_operated(id), BoundaryStatus::PhaseMismatch);
	REJECTS(state, state.commit(id, &receipt), BoundaryStatus::PhaseMismatch);

	CHECK(state.validate(id) == BoundaryStatus::Ok);
	REJECTS(state, state.validate(id), BoundaryStatus::PhaseMismatch);
	REJECTS(state, state.commit(id, &receipt), BoundaryStatus::PhaseMismatch);

	CHECK(state.mark_operated(id) == BoundaryStatus::Ok);
	REJECTS(state, state.mark_operated(id), BoundaryStatus::PhaseMismatch);
	REJECTS(state, state.validate(id), BoundaryStatus::PhaseMismatch);
	REJECTS(state, state.commit(id, 0), BoundaryStatus::InvalidClaim);

	CHECK(state.commit(id, &receipt) == BoundaryStatus::Ok);
	CHECK(receipt.txn == id);
	/* The pending transaction is consumed exactly once. */
	REJECTS(state, state.commit(id, &receipt), BoundaryStatus::NoPendingTransaction);
	REJECTS(state, state.validate(id), BoundaryStatus::NoPendingTransaction);
	REJECTS(state, state.mark_operated(id), BoundaryStatus::NoPendingTransaction);
	CHECK(state.depth() == 1);
	CHECK(state.generation() == 2);
}

static void test_frames_visible_only_at_commit(void)
{
	NkDrBoundaryState state;
	init_root(state);

	TxnId id;
	const BoundarySnapshot before = state.snapshot();
	CHECK(state.stage_control_transfer(make_claim(2, 200), &id) == BoundaryStatus::Ok);
	CHECK(state.depth() == 0);
	CHECK(state.generation() == 1);
	CHECK(state.validate(id) == BoundaryStatus::Ok);
	CHECK(state.depth() == 0);
	CHECK(state.mark_operated(id) == BoundaryStatus::Ok);
	CHECK(state.depth() == 0);
	CHECK(state.generation() == 1);

	/* Aborting after the operation phase restores the committed picture. */
	CHECK(state.abort_pending(id) == BoundaryStatus::Ok);
	const BoundarySnapshot after_abort = state.snapshot();
	CHECK(after_abort.depth == before.depth);
	CHECK(after_abort.generation == before.generation);
	CHECK(after_abort.root.same_frame(before.root));
	CHECK(!after_abort.pending_present);
	/* Only the transaction counter moved, so the images are not identical. */
	CHECK(!snapshot_bytes_equal(before, after_abort));
	CHECK(!snapshot_fields_equal(before, after_abort));
	CHECK(after_abort.next_txn_value == before.next_txn_value + 1);
}

static void test_snapshot_parity_covers_every_field(void)
{
	NkDrBoundaryState a;
	NkDrBoundaryState b;
	init_root(a);
	init_root(b);
	CHECK(snapshot_fields_equal(a.snapshot(), b.snapshot()));
	CHECK(snapshot_bytes_equal(a.snapshot(), b.snapshot()));

	commit_push(a, &NkDrBoundaryState::stage_control_transfer, make_claim(2, 200),
	            FrameKind::Call68k);
	CHECK(!snapshot_fields_equal(a.snapshot(), b.snapshot()));
	CHECK(!snapshot_bytes_equal(a.snapshot(), b.snapshot()));

	commit_push(b, &NkDrBoundaryState::stage_control_transfer, make_claim(2, 200),
	            FrameKind::Call68k);
	CHECK(snapshot_fields_equal(a.snapshot(), b.snapshot()));
	CHECK(snapshot_bytes_equal(a.snapshot(), b.snapshot()));

	/* Generation alone is never authority: equal generations with a
	   different frame claim must still compare unequal. */
	NkDrBoundaryState c;
	init_root(c);
	FrameClaim divergent = make_claim(2, 200);
	divergent.target = known_target(99, 200, 0x3ff);
	commit_push(c, &NkDrBoundaryState::stage_control_transfer, divergent,
	            FrameKind::Call68k);
	CHECK(c.snapshot().generation == a.snapshot().generation);
	CHECK(c.snapshot().depth == a.snapshot().depth);
	CHECK(!snapshot_fields_equal(a.snapshot(), c.snapshot()));
	CHECK(!snapshot_bytes_equal(a.snapshot(), c.snapshot()));

	/* A popped slot must leave no residue a later push could inherit. */
	NkDrBoundaryState d;
	init_root(d);
	const FrameId f = commit_push(d, &NkDrBoundaryState::stage_control_transfer,
	                              make_claim(2, 200), FrameKind::Call68k);
	commit_pop(d, f, FrameKind::Call68k, 0);
	const BoundarySnapshot cleared = d.snapshot();
	CHECK(cleared.frames[0].kind == FrameKind::Invalid);
	CHECK(!cleared.frames[0].id.valid());
}

/*
 * Mutation-driven parity coverage. Each case builds two states that agree on
 * everything EXCEPT one field, so dropping that field from either comparison
 * method makes the case pass and the gate rot. Without these, an implementation
 * that omitted the pending transaction entirely still passed the suite.
 */
static void test_parity_detects_pending_and_frame_fields(void)
{
	/* Pending transaction content only: same root, depth, generation, and
	   transaction counter; different staged claim. */
	NkDrBoundaryState a;
	NkDrBoundaryState b;
	init_root(a);
	init_root(b);
	TxnId ia;
	TxnId ib;
	CHECK(a.stage_control_transfer(make_claim(2, 200), &ia) == BoundaryStatus::Ok);
	CHECK(b.stage_control_transfer(make_claim(3, 300), &ib) == BoundaryStatus::Ok);
	CHECK(ia == ib);
	CHECK(a.snapshot().generation == b.snapshot().generation);
	CHECK(a.snapshot().depth == b.snapshot().depth);
	CHECK(a.snapshot().next_txn_value == b.snapshot().next_txn_value);
	CHECK(!snapshot_fields_equal(a.snapshot(), b.snapshot()));
	CHECK(!snapshot_bytes_equal(a.snapshot(), b.snapshot()));

	/* Pending phase only. */
	NkDrBoundaryState c;
	NkDrBoundaryState d;
	init_root(c);
	init_root(d);
	TxnId ic;
	TxnId id;
	CHECK(c.stage_control_transfer(make_claim(2, 200), &ic) == BoundaryStatus::Ok);
	CHECK(d.stage_control_transfer(make_claim(2, 200), &id) == BoundaryStatus::Ok);
	CHECK(snapshot_fields_equal(c.snapshot(), d.snapshot()));
	CHECK(snapshot_bytes_equal(c.snapshot(), d.snapshot()));
	CHECK(d.validate(id) == BoundaryStatus::Ok);
	CHECK(!snapshot_fields_equal(c.snapshot(), d.snapshot()));
	CHECK(!snapshot_bytes_equal(c.snapshot(), d.snapshot()));

	/* Pending presence only: abort restores everything but the counter, so
	   compare against a twin whose counter was advanced the same way. */
	NkDrBoundaryState e;
	init_root(e);
	TxnId ie;
	CHECK(e.stage_control_transfer(make_claim(2, 200), &ie) == BoundaryStatus::Ok);
	const BoundarySnapshot with_pending = e.snapshot();
	CHECK(e.abort_pending(ie) == BoundaryStatus::Ok);
	const BoundarySnapshot without_pending = e.snapshot();
	CHECK(with_pending.next_txn_value == without_pending.next_txn_value);
	CHECK(with_pending.generation == without_pending.generation);
	CHECK(with_pending.depth == without_pending.depth);
	CHECK(!snapshot_fields_equal(with_pending, without_pending));
	CHECK(!snapshot_bytes_equal(with_pending, without_pending));

	/* Committed-by identity only. Both states burn one transaction id and
	   commit one frame; only the ORDER differs, so the frames are identical
	   apart from which transaction committed them. */
	NkDrBoundaryState f;
	NkDrBoundaryState g;
	init_root(f);
	init_root(g);
	TxnId burn;
	CHECK(f.stage_control_transfer(make_claim(9, 900), &burn) == BoundaryStatus::Ok);
	CHECK(f.abort_pending(burn) == BoundaryStatus::Ok);
	commit_push(f, &NkDrBoundaryState::stage_control_transfer, make_claim(2, 200),
	            FrameKind::Call68k);
	commit_push(g, &NkDrBoundaryState::stage_control_transfer, make_claim(2, 200),
	            FrameKind::Call68k);
	TxnId burn2;
	CHECK(g.stage_control_transfer(make_claim(9, 900), &burn2) == BoundaryStatus::Ok);
	CHECK(g.abort_pending(burn2) == BoundaryStatus::Ok);
	CHECK(f.snapshot().next_txn_value == g.snapshot().next_txn_value);
	CHECK(f.snapshot().generation == g.snapshot().generation);
	CHECK(f.snapshot().depth == g.snapshot().depth);
	CHECK(f.top().id == g.top().id);
	CHECK(f.top().kind == g.top().kind);
	CHECK(f.top().committed_by != g.top().committed_by);
	CHECK(!snapshot_fields_equal(f.snapshot(), g.snapshot()));
	CHECK(!snapshot_bytes_equal(f.snapshot(), g.snapshot()));
}

/*
 * The parity image walks every frame slot, not just the live prefix. That is
 * only worth anything if popping really clears the vacated slot, so assert the
 * residue invariant directly across the whole array.
 */
static void test_vacated_slots_hold_no_residue(void)
{
	NkDrBoundaryState state;
	init_root(state);
	const ContextFrame blank;

	FrameId ids[kMaxBoundaryDepth];
	for (uint32_t i = 0; i < static_cast<uint32_t>(kMaxBoundaryDepth); ++i) {
		ids[i] = commit_push(state, &NkDrBoundaryState::stage_control_transfer,
		                     make_claim(2 + i, 200 + i), FrameKind::Call68k);
	}
	for (uint32_t i = kMaxBoundaryDepth; i > 0; --i) {
		commit_pop(state, ids[i - 1], FrameKind::Call68k, i - 1);
		const BoundarySnapshot s = state.snapshot();
		CHECK(s.depth == i - 1);
		for (uint32_t j = s.depth; j < static_cast<uint32_t>(kMaxBoundaryDepth); ++j)
			CHECK(s.frames[j].same_frame(blank));
	}
}

static void test_storage_exception_is_not_a_transaction(void)
{
	NkDrBoundaryState state;
	init_root(state);
	commit_push(state, &NkDrBoundaryState::stage_control_transfer, make_claim(2, 200),
	            FrameKind::Call68k);

	TxnId id;
	CHECK(state.stage_exception(make_claim(3, 300), &id) == BoundaryStatus::Ok);
	CHECK(state.validate(id) == BoundaryStatus::Ok);

	const BoundarySnapshot before = state.snapshot();
	StorageObservation dsi = state.observe_restartable_data_storage_exception();
	StorageObservation isi = state.observe_restartable_instruction_storage_exception();
	const BoundarySnapshot after = state.snapshot();

	CHECK(dsi.status == BoundaryStatus::Ok);
	CHECK(dsi.pending_present);
	CHECK(dsi.pending_id == id);
	CHECK(dsi.pending_phase == TxnPhase::Validated);
	CHECK(isi.pending_id == id);
	CHECK(isi.pending_phase == TxnPhase::Validated);
	CHECK(snapshot_fields_equal(before, after));
	CHECK(snapshot_bytes_equal(before, after));

	/* Also parity against an independently built twin that never observed a
	   storage exception, so the comparison is doing real work rather than
	   comparing one image with itself. */
	NkDrBoundaryState twin;
	init_root(twin);
	commit_push(twin, &NkDrBoundaryState::stage_control_transfer, make_claim(2, 200),
	            FrameKind::Call68k);
	TxnId twin_id;
	CHECK(twin.stage_exception(make_claim(3, 300), &twin_id) == BoundaryStatus::Ok);
	CHECK(twin.validate(twin_id) == BoundaryStatus::Ok);
	CHECK(snapshot_fields_equal(twin.snapshot(), after));
	CHECK(snapshot_bytes_equal(twin.snapshot(), after));

	/* Delivery and return retry the same staged transaction. */
	CHECK(state.mark_operated(id) == BoundaryStatus::Ok);
	BoundaryReceipt receipt;
	CHECK(state.commit(id, &receipt) == BoundaryStatus::Ok);
	CHECK(receipt.txn == id);
	CHECK(state.depth() == 2);

	NkDrBoundaryState empty;
	CHECK(empty.observe_restartable_data_storage_exception().status ==
	      BoundaryStatus::NotInitialized);
	CHECK(!empty.observe_restartable_instruction_storage_exception().pending_present);
}

// ------------------------------------------------------- #1053 fixture replay

struct FixtureEvent {
	const char *scenario;
	const char *alias;
	const char *event_id;
	const char *correlation;
	int ordinal;
};

static const FixtureEvent kFixtureEvents[] = {
#define NS_FIXTURE_EVENT(scenario, alias, event_id, txn, ordinal) \
	{ scenario, alias, event_id, txn, ordinal },
	NS_FIXTURE_EVENTS
#undef NS_FIXTURE_EVENT
};

struct FixtureScenario {
	const char *id;
	const char *external_parent;
};

static const FixtureScenario kFixtureScenarios[] = {
#define NS_FIXTURE_SCENARIO(id, parent) { id, parent },
	NS_FIXTURE_SCENARIOS
#undef NS_FIXTURE_SCENARIO
};

struct FixtureReject {
	const char *id;
	const char *family;
};

static const FixtureReject kFixtureRejects[] = {
#define NS_FIXTURE_REJECT(id, family) { id, family },
	NS_FIXTURE_REJECTS
#undef NS_FIXTURE_REJECT
};

struct FixtureFamily {
	const char *id;
	const char *status;
};

static const FixtureFamily kFixtureFamilies[] = {
#define NS_FIXTURE_FAMILY(id, status) { id, status },
	NS_FIXTURE_FAMILIES
#undef NS_FIXTURE_FAMILY
};

/*
 * Walks one scenario's events in fixture order. Every replay must consume all
 * of them, so a scenario cannot quietly skip an observation it cannot model.
 */
class FixtureReplay {
public:
	explicit FixtureReplay(const char *scenario)
		: scenario_(scenario), consumed_(0), total_(0)
	{
		for (size_t i = 0; i < sizeof(kFixtureEvents) / sizeof(kFixtureEvents[0]); ++i) {
			if (strcmp(kFixtureEvents[i].scenario, scenario) == 0)
				++total_;
		}
		CHECK(total_ > 0);
	}

	const FixtureEvent &take(const char *alias)
	{
		const FixtureEvent *found = 0;
		size_t seen = 0;
		for (size_t i = 0; i < sizeof(kFixtureEvents) / sizeof(kFixtureEvents[0]); ++i) {
			if (strcmp(kFixtureEvents[i].scenario, scenario_) != 0)
				continue;
			if (seen == consumed_) {
				found = &kFixtureEvents[i];
				break;
			}
			++seen;
		}
		CHECK(found != 0);
		CHECK(strcmp(found->alias, alias) == 0);
		CHECK(found->ordinal == static_cast<int>(consumed_));
		++consumed_;
		return *found;
	}

	void assert_complete() const { CHECK(consumed_ == total_); }

	const char *external_parent() const
	{
		for (size_t i = 0; i < sizeof(kFixtureScenarios) / sizeof(kFixtureScenarios[0]); ++i) {
			if (strcmp(kFixtureScenarios[i].id, scenario_) == 0)
				return kFixtureScenarios[i].external_parent;
		}
		CHECK(false);
		return "";
	}

private:
	const char *scenario_;
	size_t consumed_;
	size_t total_;
};

/*
 * DR fetch/dispatch is stream observation, not a boundary transaction, so this
 * scenario must leave the observer untouched. The assertion is only meaningful
 * next to a liveness control, so the same state then replays an admitted call
 * scenario and MUST change: without the control, "nothing happened" would also
 * pass on a state machine that does nothing at all.
 */
static void replay_dr_fetch_dispatch(void)
{
	NkDrBoundaryState state;
	init_root(state);
	const BoundarySnapshot before = state.snapshot();

	FixtureReplay replay("dr-fetch-dispatch");
	const FixtureEvent &fetch = replay.take("fetch");
	const FixtureEvent &dispatch = replay.take("dispatch");
	CHECK(strcmp(fetch.correlation, dispatch.correlation) == 0);
	replay.assert_complete();

	CHECK(!state.has_pending());
	CHECK(state.depth() == 0);
	CHECK(snapshot_fields_equal(before, state.snapshot()));
	CHECK(snapshot_bytes_equal(before, state.snapshot()));

	/* Positive control on the same state. */
	FixtureReplay control("ordinary-jsr-balanced");
	TxnId id;
	control.take("producer");
	control.take("producer-effect");
	CHECK(state.stage_control_transfer(make_claim(2, 200), &id) == BoundaryStatus::Ok);
	control.take("target-word-0");
	control.take("target-high-insert");
	control.take("target-low-insert");
	control.take("target-ctr-install");
	control.take("target-lr-install");
	control.take("target-word-1");
	CHECK(state.validate(id) == BoundaryStatus::Ok);
	control.take("return-push");
	control.take("push-successor");
	CHECK(state.mark_operated(id) == BoundaryStatus::Ok);
	BoundaryReceipt receipt;
	CHECK(state.commit(id, &receipt) == BoundaryStatus::Ok);
	control.take("rts-target-read");
	TxnId ret;
	CHECK(state.stage_return(receipt.frame, FrameKind::Call68k,
	                         known_return(80, 81, 0x800), &ret) == BoundaryStatus::Ok);
	CHECK(state.validate(ret) == BoundaryStatus::Ok);
	control.take("rts-successor");
	CHECK(state.mark_operated(ret) == BoundaryStatus::Ok);
	BoundaryReceipt return_receipt;
	CHECK(state.commit(ret, &return_receipt) == BoundaryStatus::Ok);
	control.take("resumed-continuation");
	control.assert_complete();
	CHECK(state.depth() == 0);
	CHECK(!snapshot_fields_equal(before, state.snapshot()));
	CHECK(!snapshot_bytes_equal(before, state.snapshot()));
}

static void replay_ordinary_jsr_entry(void)
{
	NkDrBoundaryState state;
	init_root(state);

	FixtureReplay replay("ordinary-jsr-balanced");
	TxnId id;
	replay.take("producer");
	replay.take("producer-effect");
	CHECK(state.stage_control_transfer(make_claim(2, 200), &id) == BoundaryStatus::Ok);
	replay.take("target-word-0");
	replay.take("target-high-insert");
	replay.take("target-low-insert");
	replay.take("target-ctr-install");
	replay.take("target-lr-install");
	replay.take("target-word-1");
	CHECK(state.validate(id) == BoundaryStatus::Ok);
	replay.take("return-push");
	replay.take("push-successor");
	CHECK(state.mark_operated(id) == BoundaryStatus::Ok);
	BoundaryReceipt push_receipt;
	CHECK(state.commit(id, &push_receipt) == BoundaryStatus::Ok);
	CHECK(state.depth() == 1);

	TxnId ret;
	replay.take("rts-target-read");
	CHECK(state.stage_return(push_receipt.frame, FrameKind::Call68k,
	                         known_return(80, 81, 0x800), &ret) == BoundaryStatus::Ok);
	CHECK(state.validate(ret) == BoundaryStatus::Ok);
	replay.take("rts-successor");
	CHECK(state.mark_operated(ret) == BoundaryStatus::Ok);
	BoundaryReceipt return_receipt;
	CHECK(state.commit(ret, &return_receipt) == BoundaryStatus::Ok);
	replay.take("resumed-continuation");
	replay.assert_complete();

	CHECK(state.depth() == 0);
	CHECK(push_receipt.frame_kind == FrameKind::Call68k);
	CHECK(return_receipt.frame == push_receipt.frame);
}

/*
 * The manifest correlation id "exception-0" spans entry AND return. It is a
 * lifetime id, not a live transaction id, so it replays as two sequential
 * transactions joined through the committed exception frame.
 */
static void replay_exception_entry_rte(void)
{
	NkDrBoundaryState state;
	init_root(state);

	FixtureReplay replay("exception-entry-rte");
	TxnId entry;
	const FixtureEvent &bank_save = replay.take("bank-save");
	replay.take("bank-load");
	CHECK(state.stage_exception(make_claim(2, 200), &entry) == BoundaryStatus::Ok);
	replay.take("frame-start");
	replay.take("saved-pc-store");
	replay.take("vector-select");
	replay.take("handler-target-load");
	replay.take("frame-vector-store");
	CHECK(state.validate(entry) == BoundaryStatus::Ok);
	replay.take("handler-first-fetch");
	replay.take("entry-successor");
	CHECK(state.mark_operated(entry) == BoundaryStatus::Ok);
	BoundaryReceipt entry_receipt;
	CHECK(state.commit(entry, &entry_receipt) == BoundaryStatus::Ok);
	CHECK(entry_receipt.frame_kind == FrameKind::Exception68k);
	CHECK(state.depth() == 1);

	const FixtureEvent &saved = replay.take("saved-target-read");
	TxnId ret;
	CHECK(state.stage_return(entry_receipt.frame, FrameKind::Exception68k,
	                         known_return(80, 81, 0x800), &ret) == BoundaryStatus::Ok);
	CHECK(ret != entry);
	CHECK(state.validate(ret) == BoundaryStatus::Ok);
	replay.take("rte-helper-call");
	replay.take("rte-frame-add4");
	replay.take("rte-frame-add8");
	replay.take("rte-sr-call");
	replay.take("rte-sr-load");
	replay.take("rte-sr-decode");
	replay.take("rte-sr-ctr-install");
	replay.take("rte-sr-no-change");
	const FixtureEvent &resumed = replay.take("resumed-first-fetch");
	CHECK(state.mark_operated(ret) == BoundaryStatus::Ok);
	replay.take("rte-entry-successor");
	BoundaryReceipt return_receipt;
	CHECK(state.commit(ret, &return_receipt) == BoundaryStatus::Ok);
	replay.assert_complete();

	/* One correlation id, two live transactions. */
	CHECK(strcmp(bank_save.correlation, saved.correlation) == 0);
	CHECK(strcmp(saved.correlation, resumed.correlation) == 0);
	CHECK(state.depth() == 0);
	CHECK(return_receipt.frame == entry_receipt.frame);
}

static void replay_inner_handler_call_return(void)
{
	NkDrBoundaryState state;
	init_root(state);

	FixtureReplay replay("inner-handler-call-return");
	/* The scenario names an external parent transaction, so the exception
	   frame it belongs to must already be committed. */
	CHECK(strcmp(replay.external_parent(), "exception-0") == 0);
	const FrameId parent = commit_push(state, &NkDrBoundaryState::stage_exception,
	                                   make_claim(2, 200), FrameKind::Exception68k);

	TxnId inner;
	replay.take("inner-producer");
	CHECK(state.stage_control_transfer(make_claim(3, 300), &inner) == BoundaryStatus::Ok);
	CHECK(state.pending().staged.parent == parent);
	replay.take("inner-target-word-0");
	replay.take("inner-target-word-1");
	CHECK(state.validate(inner) == BoundaryStatus::Ok);
	replay.take("inner-return-push");
	CHECK(state.mark_operated(inner) == BoundaryStatus::Ok);
	BoundaryReceipt inner_receipt;
	CHECK(state.commit(inner, &inner_receipt) == BoundaryStatus::Ok);
	replay.take("inner-target-prefix");
	CHECK(state.depth() == 2);

	TxnId ret;
	replay.take("activation-target-read");
	CHECK(state.stage_return(inner_receipt.frame, FrameKind::Call68k,
	                         known_return(82, 83, 0x820), &ret) == BoundaryStatus::Ok);
	CHECK(state.validate(ret) == BoundaryStatus::Ok);
	replay.take("activation-stack-replacement");
	replay.take("activation-first-fetch");
	replay.take("activation-fetch-successor");
	CHECK(state.mark_operated(ret) == BoundaryStatus::Ok);
	BoundaryReceipt ret_receipt;
	CHECK(state.commit(ret, &ret_receipt) == BoundaryStatus::Ok);
	replay.assert_complete();

	CHECK(state.depth() == 1);
	CHECK(state.top().id == parent);
}

static void replay_nested_exception_lifo(void)
{
	NkDrBoundaryState state;
	init_root(state);

	FixtureReplay replay("nested-exception-lifo");
	TxnId outer;
	replay.take("outer-frame");
	CHECK(state.stage_exception(make_claim(2, 200), &outer) == BoundaryStatus::Ok);
	CHECK(state.validate(outer) == BoundaryStatus::Ok);
	replay.take("outer-handler");
	CHECK(state.mark_operated(outer) == BoundaryStatus::Ok);
	BoundaryReceipt outer_receipt;
	CHECK(state.commit(outer, &outer_receipt) == BoundaryStatus::Ok);

	TxnId inner;
	replay.take("inner-frame");
	CHECK(state.stage_exception(make_claim(3, 300), &inner) == BoundaryStatus::Ok);
	CHECK(state.validate(inner) == BoundaryStatus::Ok);
	replay.take("inner-handler");
	CHECK(state.mark_operated(inner) == BoundaryStatus::Ok);
	BoundaryReceipt inner_receipt;
	CHECK(state.commit(inner, &inner_receipt) == BoundaryStatus::Ok);
	CHECK(state.depth() == 2);

	/* Retiring the outer frame first is a LIFO mismatch, not a deep pop. */
	TxnId bad;
	REJECTS(state, state.stage_return(outer_receipt.frame, FrameKind::Exception68k,
	                                  known_return(84, 85, 0x840), &bad),
	        BoundaryStatus::LifoMismatch);

	TxnId inner_ret;
	replay.take("inner-saved-target");
	CHECK(state.stage_return(inner_receipt.frame, FrameKind::Exception68k,
	                         known_return(86, 87, 0x860), &inner_ret) == BoundaryStatus::Ok);
	CHECK(state.validate(inner_ret) == BoundaryStatus::Ok);
	replay.take("inner-resumed-fetch");
	CHECK(state.mark_operated(inner_ret) == BoundaryStatus::Ok);
	BoundaryReceipt r1;
	CHECK(state.commit(inner_ret, &r1) == BoundaryStatus::Ok);
	CHECK(state.depth() == 1);

	TxnId outer_ret;
	replay.take("outer-saved-target");
	CHECK(state.stage_return(outer_receipt.frame, FrameKind::Exception68k,
	                         known_return(88, 89, 0x880), &outer_ret) == BoundaryStatus::Ok);
	CHECK(state.validate(outer_ret) == BoundaryStatus::Ok);
	replay.take("outer-resumed-fetch");
	CHECK(state.mark_operated(outer_ret) == BoundaryStatus::Ok);
	BoundaryReceipt r2;
	CHECK(state.commit(outer_ret, &r2) == BoundaryStatus::Ok);
	replay.assert_complete();
	CHECK(state.depth() == 0);
}

static void replay_mixedmode_portable_call(void)
{
	NkDrBoundaryState state;
	init_root(state);

	FixtureReplay replay("mixedmode-portable-call");
	TxnId id;
	replay.take("mixedmode-producer");
	CHECK(state.stage_mixed_mode_enter(FrameKind::MixedMode, make_claim(2, 200), &id) ==
	      BoundaryStatus::Ok);
	replay.take("mixedmode-target-word-0");
	replay.take("mixedmode-target-word-1");
	CHECK(state.validate(id) == BoundaryStatus::Ok);
	replay.take("mixedmode-return-push");
	CHECK(state.mark_operated(id) == BoundaryStatus::Ok);
	replay.take("mixedmode-continuation");
	BoundaryReceipt receipt;
	CHECK(state.commit(id, &receipt) == BoundaryStatus::Ok);
	replay.assert_complete();

	CHECK(receipt.frame_kind == FrameKind::MixedMode);
	CHECK(receipt.family == TxnFamily::MixedMode);
	CHECK(state.depth() == 1);
}

static void test_fixture_catalogue(void)
{
	const size_t scenarios = sizeof(kFixtureScenarios) / sizeof(kFixtureScenarios[0]);
	const size_t rejects = sizeof(kFixtureRejects) / sizeof(kFixtureRejects[0]);
	const size_t families = sizeof(kFixtureFamilies) / sizeof(kFixtureFamilies[0]);
	CHECK(scenarios == 11);
	CHECK(rejects == 10);  /* #1088: common EDP, allocator, and sparse linker evidence */
	/* Keep the catalogue guard aligned with the admitted PC-relative-JSR owner
	   fixture; the observer test separately composes its interpreter provenance. */
	CHECK(families == 14);

	/* No explicitly rejected family has an admitted replay scenario. The broad
	   context-save-restore reject remains distinct from the exact keyed
	   ContextBlock r1 receipt admitted by contextblock-r1-save-restore. */
	bool saw_context_reject = false;
	for (size_t r = 0; r < rejects; ++r) {
		for (size_t s = 0; s < scenarios; ++s)
			CHECK(strcmp(kFixtureRejects[r].family, kFixtureScenarios[s].id) != 0);
		if (strcmp(kFixtureRejects[r].family, "context-save-restore") == 0)
			saw_context_reject = true;
	}
	CHECK(saw_context_reject);

	for (size_t f = 0; f < families; ++f)
		CHECK(strcmp(kFixtureFamilies[f].status, "conditional-admit") == 0);
}

// ------------------------------------------------------------ mutation tests

/*
 * Stack authority is a question about USE, not about admission. A lifetime with
 * an unestablished stack is tracked honestly; asking it for stack authority
 * fails closed and writes nothing.
 */
static void test_stack_authority_is_a_use_time_question(void)
{
	NkDrBoundaryState state;
	init_root(state);

	/* A frame WITH an established stack answers, and answers exactly. */
	FrameClaim known = make_claim(2, 200);
	const FrameId with_stack = commit_push(state,
		&NkDrBoundaryState::stage_control_transfer, known, FrameKind::Call68k);
	StackRef out;
	CHECK(state.stack_authority(with_stack, &out) == BoundaryStatus::Ok);
	CHECK(out.same_claim(known.stack));

	/* A frame WITHOUT one is still tracked, but refuses. */
	FrameClaim unknown_stack = make_claim(3, 300);
	unknown_stack.stack = StackRef::unknown();
	const FrameId without = commit_push(state,
		&NkDrBoundaryState::stage_control_transfer, unknown_stack, FrameKind::Call68k);
	CHECK(state.depth() == 2);
	StackRef sentinel = known_stack(9, 9, 9);
	CHECK(state.stack_authority(without, &sentinel) ==
	      BoundaryStatus::StackOwnershipUnknown);
	CHECK(sentinel.same_claim(known_stack(9, 9, 9)));

	/* Inheritance is not promotion: the child does not acquire its parent's
	   stack just by sitting above it in the LIFO. */
	CHECK(!state.top().stack.is_known());

	/* Unknown frames, unknown ids, and a null out-param all fail closed. */
	CHECK(state.stack_authority(frame_id(99), &sentinel) ==
	      BoundaryStatus::LifoMismatch);
	CHECK(state.stack_authority(FrameId(), &sentinel) ==
	      BoundaryStatus::InvalidClaim);
	CHECK(state.stack_authority(with_stack, 0) == BoundaryStatus::InvalidClaim);
	NkDrBoundaryState empty;
	CHECK(empty.stack_authority(frame_id(1), &sentinel) ==
	      BoundaryStatus::NotInitialized);

	/* Asking never mutates. */
	const BoundarySnapshot before = state.snapshot();
	state.stack_authority(without, &sentinel);
	state.stack_authority(with_stack, &sentinel);
	CHECK(snapshot_fields_equal(before, state.snapshot()));
	CHECK(snapshot_bytes_equal(before, state.snapshot()));
}

static void test_authority_loss_censors_without_return_receipts(void)
{
	NkDrBoundaryState state;
	BoundaryCensorReceipt receipt;
	REJECTS(state, state.censor_committed(&receipt),
	        BoundaryStatus::NotInitialized);
	init_root(state);
	const FrameId a = commit_push(state,
		&NkDrBoundaryState::stage_exception, make_claim(2, 200),
		FrameKind::Exception68k);
	commit_push(state, &NkDrBoundaryState::stage_exception,
		make_claim(3, 300), FrameKind::Exception68k);
	const uint64_t generation = state.generation();
	TxnId pending;
	CHECK(state.stage_return(state.top().id, FrameKind::Exception68k,
		known_return(3, 300, 3), &pending) == BoundaryStatus::Ok);
	REJECTS(state, state.censor_committed(&receipt),
	        BoundaryStatus::TransactionAlreadyPending);
	CHECK(state.abort_pending(pending) == BoundaryStatus::Ok);
	CHECK(state.censor_committed(&receipt) == BoundaryStatus::Ok);
	CHECK(receipt.depth_before == 2 && receipt.depth_after == 0);
	CHECK(receipt.generation_before == generation);
	CHECK(receipt.generation_after == generation + 1);
	CHECK(state.depth() == 0);
	CHECK(state.top().kind == FrameKind::Root68k);
	/* No Return transaction or receipt was manufactured; stale identities
	 * remain unusable after the accepted authority-revocation event. */
	TxnId stale;
	REJECTS(state, state.stage_return(a, FrameKind::Exception68k,
		known_return(2, 200, 2), &stale), BoundaryStatus::DepthUnderflow);
}

static void test_mutations(void)
{
	/* An Unknown stack observation stays Unknown through every API. */
	NkDrBoundaryState state;
	init_root(state);
	FrameClaim d7b4 = make_claim(2, 200);
	d7b4.stack = StackRef::unknown();
	TxnId id;
	CHECK(state.stage_exception(d7b4, &id) == BoundaryStatus::Ok);
	CHECK(state.validate(id) == BoundaryStatus::Ok);
	CHECK(state.mark_operated(id) == BoundaryStatus::Ok);
	BoundaryReceipt d7b4_receipt;
	CHECK(state.commit(id, &d7b4_receipt) == BoundaryStatus::Ok);
	/* The lifetime is tracked, but the stack it ran on is not authority and
	   cannot be obtained from it. This is the d7b4 rule at the point of use. */
	StackRef obtained = known_stack(5, 5, 5);
	CHECK(state.stack_authority(d7b4_receipt.frame, &obtained) ==
	      BoundaryStatus::StackOwnershipUnknown);
	CHECK(obtained.same_claim(known_stack(5, 5, 5)));
	CHECK(!d7b4.stack.is_known());
	CHECK(d7b4.stack.realm() == StreamRealm::Unknown);
	commit_pop(state, d7b4_receipt.frame, FrameKind::Exception68k, 0);

	/* A committed frame's inherited stack claim is exactly the producer's. */
	FrameClaim good = make_claim(2, 200);
	const FrameId f = commit_push(state, &NkDrBoundaryState::stage_control_transfer,
	                              good, FrameKind::Call68k);
	CHECK(state.top().stack.same_claim(good.stack));
	CHECK(state.top().id == f);

	/* A return observation cannot commit a different frame. */
	NkDrBoundaryState two;
	init_root(two);
	const FrameId a = commit_push(two, &NkDrBoundaryState::stage_control_transfer,
	                              make_claim(2, 200), FrameKind::Call68k);
	const FrameId b = commit_push(two, &NkDrBoundaryState::stage_control_transfer,
	                              make_claim(3, 300), FrameKind::Call68k);
	TxnId ret;
	CHECK(two.stage_return(b, FrameKind::Call68k, known_return(1, 2, 3), &ret) ==
	      BoundaryStatus::Ok);
	CHECK(two.validate(ret) == BoundaryStatus::Ok);
	CHECK(two.mark_operated(ret) == BoundaryStatus::Ok);
	/* A second, unrelated transaction id cannot consume this commit. */
	BoundaryReceipt receipt;
	REJECTS(two, two.commit(TxnId::from_producer(ret.value() + 7), &receipt),
	        BoundaryStatus::UnknownTransactionId);
	CHECK(two.commit(ret, &receipt) == BoundaryStatus::Ok);
	CHECK(receipt.frame == b);
	CHECK(receipt.frame != a);
	CHECK(two.top().id == a);
}

int main()
{
	test_reference_claims();
	test_producer_generation_contract();
	test_default_state_is_empty();
	test_nested_lifecycle();
	test_host_reentry_and_context_switch();
	test_push_rejections();
	test_depth_overflow();
	test_pop_rejections();
	test_one_pending_transaction();
	test_phase_and_identity_rejections();
	test_frames_visible_only_at_commit();
	test_snapshot_parity_covers_every_field();
	test_parity_detects_pending_and_frame_fields();
	test_vacated_slots_hold_no_residue();
	test_storage_exception_is_not_a_transaction();
	replay_dr_fetch_dispatch();
	replay_ordinary_jsr_entry();
	replay_exception_entry_rte();
	replay_inner_handler_call_return();
	replay_nested_exception_lifo();
	replay_mixedmode_portable_call();
	test_fixture_catalogue();
	test_stack_authority_is_a_use_time_question();
	test_authority_loss_censors_without_return_receipts();
	test_mutations();
	printf("nk-dr boundary state: PASS (%u checks)\n", checks);
	return 0;
}
