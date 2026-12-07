/*
 * nk_dr_boundary_state.cpp - Observer-only NanoKernel/DR boundary state machine.
 *
 * Every mutating entry point validates completely before it assigns anything,
 * so a rejected transition leaves the whole state byte-identical. That is not
 * a stylistic preference: the failure mode this contract exists to prevent is
 * a half-applied boundary lifetime that a later observation then "repairs" by
 * borrowing an unrelated frame or pending transaction.
 *
 * Nothing here reads or writes guest memory, resolves an address, mints a
 * translation witness, or consults CPU/JIT/VM state. Refs #1081.
 */
#include "nk_dr_boundary_state.hpp"

#include <string.h>

namespace newsheep {
namespace nkdr {

// ---------------------------------------------------------------- equality

bool ContextFrame::same_frame(const ContextFrame &other) const
{
	return id == other.id && parent == other.parent &&
	       parent_generation == other.parent_generation &&
	       producer_generation == other.producer_generation && kind == other.kind &&
	       owner == other.owner &&
	       current_stream.same_claim(other.current_stream) &&
	       parent_stream.same_claim(other.parent_stream) &&
	       target.same_claim(other.target) &&
	       return_ref.same_claim(other.return_ref) &&
	       stack.same_claim(other.stack) &&
	       committed_by == other.committed_by;
}

bool BoundaryTxn::same_txn(const BoundaryTxn &other) const
{
	return id == other.id && family == other.family && phase == other.phase &&
	       direction == other.direction && effect == other.effect &&
	       staged.same_frame(other.staged) &&
	       expected_top == other.expected_top &&
	       expected_kind == other.expected_kind &&
	       resumed_target.same_claim(other.resumed_target) &&
	       parent_generation == other.parent_generation;
}

// ------------------------------------------------------------- parity image

bool snapshot_fields_equal(const BoundarySnapshot &a, const BoundarySnapshot &b)
{
	if (a.initialized != b.initialized || a.depth != b.depth ||
	    a.next_txn_value != b.next_txn_value || a.generation != b.generation ||
	    a.pending_present != b.pending_present)
		return false;
	if (!a.root.same_frame(b.root))
		return false;
	/*
	 * Compare every slot, not just the live prefix: a stale entry above the
	 * depth is still state, and hiding it would let a rejected push leave a
	 * residue that a later push could inherit.
	 *
	 * This is defence in depth and is deliberately unobservable today --
	 * commit() clears the vacated slot on every pop, so no residue can
	 * exist for the extra slots to catch, and mutation-testing the bound
	 * back to `a.depth` does not fail the suite. The invariant that
	 * actually holds it up is asserted directly by
	 * test_vacated_slots_hold_no_residue; keep both, because the day the
	 * clear regresses this scan is what notices.
	 */
	for (int i = 0; i < kMaxBoundaryDepth; ++i) {
		if (!a.frames[i].same_frame(b.frames[i]))
			return false;
	}
	return a.pending.same_txn(b.pending);
}

namespace {

/*
 * Canonical serializer. Comparing struct object representations directly would
 * compare unspecified padding, so both snapshots are written field by field
 * into a zeroed buffer and the buffers are compared. This is an independent
 * second method from snapshot_fields_equal(), not a restatement of it.
 */
class SnapshotWriter {
public:
	SnapshotWriter(uint8_t *buffer, size_t capacity)
		: buffer_(buffer), capacity_(capacity), offset_(0) { }

	void u8(uint8_t value)
	{
		if (offset_ < capacity_)
			buffer_[offset_] = value;
		++offset_;
	}
	void u32(uint32_t value)
	{
		for (int i = 0; i < 4; ++i)
			u8(static_cast<uint8_t>((value >> (8 * i)) & 0xffu));
	}
	void u64(uint64_t value)
	{
		for (int i = 0; i < 8; ++i)
			u8(static_cast<uint8_t>((value >> (8 * i)) & 0xffu));
	}
	size_t offset() const { return offset_; }

private:
	uint8_t *buffer_;
	size_t capacity_;
	size_t offset_;
};

template <RefKind K>
void write_ref(SnapshotWriter &w, const TypedRef<K> &ref)
{
	w.u8(static_cast<uint8_t>(K));
	w.u8(static_cast<uint8_t>(ref.realm()));
	w.u8(static_cast<uint8_t>(ref.encoding()));
	w.u8(static_cast<uint8_t>(ref.state()));
	w.u32(ref.producer().value());
	w.u32(ref.owner().value());
	w.u64(ref.generation());
}

void write_frame(SnapshotWriter &w, const ContextFrame &frame)
{
	w.u32(frame.id.value());
	w.u32(frame.parent.value());
	w.u64(frame.parent_generation);
	/* Preserve the canonical field position: this is a producer-incarnation
	   token, not an MMU or translation-authority generation. */
	w.u64(frame.producer_generation);
	w.u8(static_cast<uint8_t>(frame.kind));
	w.u32(frame.owner.value());
	write_ref(w, frame.current_stream);
	write_ref(w, frame.parent_stream);
	write_ref(w, frame.target);
	write_ref(w, frame.return_ref);
	write_ref(w, frame.stack);
	w.u32(frame.committed_by.value());
}

void write_txn(SnapshotWriter &w, const BoundaryTxn &txn)
{
	w.u32(txn.id.value());
	w.u8(static_cast<uint8_t>(txn.family));
	w.u8(static_cast<uint8_t>(txn.phase));
	w.u8(static_cast<uint8_t>(txn.direction));
	w.u8(static_cast<uint8_t>(txn.effect));
	write_frame(w, txn.staged);
	w.u32(txn.expected_top.value());
	/* Redundant by construction: staging requires expected_kind to equal the
	   current top's kind, so it is never independently variable through the
	   public API. Written anyway so the image stays a complete record. */
	w.u8(static_cast<uint8_t>(txn.expected_kind));
	write_ref(w, txn.resumed_target);
	w.u64(txn.parent_generation);
}

/*
 * Sized from the bound, not guessed. Raising kMaxBoundaryDepth without raising
 * this would silently truncate the image, and snapshot_bytes_equal() would then
 * disagree with snapshot_fields_equal() forever instead of failing the build.
 */
enum {
	kRefImageBytes = 4 + 4 + 4 + 8,
	kFrameImageBytes = 4 + 4 + 8 + 8 + 1 + 4 + (5 * kRefImageBytes) + 4,
	kTxnImageBytes = 4 + 4 + kFrameImageBytes + 4 + 1 + kRefImageBytes + 8,
	kSnapshotUsedBytes = 1 + 4 + 4 + 8 + kFrameImageBytes +
	                     (kMaxBoundaryDepth * kFrameImageBytes) + 1 + kTxnImageBytes,
	kSnapshotImageBytes = 4096
};

static_assert(kSnapshotUsedBytes <= kSnapshotImageBytes,
	"snapshot image buffer is too small for kMaxBoundaryDepth");

size_t write_snapshot(const BoundarySnapshot &s, uint8_t *buffer, size_t capacity)
{
	SnapshotWriter w(buffer, capacity);
	w.u8(s.initialized ? 1u : 0u);
	w.u32(s.depth);
	w.u32(s.next_txn_value);
	w.u64(s.generation);
	write_frame(w, s.root);
	for (int i = 0; i < kMaxBoundaryDepth; ++i)
		write_frame(w, s.frames[i]);
	w.u8(s.pending_present ? 1u : 0u);
	write_txn(w, s.pending);
	return w.offset();
}

bool frame_kind_valid(FrameKind kind)
{
	switch (kind) {
	case FrameKind::Root68k:
	case FrameKind::Call68k:
	case FrameKind::Exception68k:
	case FrameKind::MixedMode:
	case FrameKind::NativeExcursion:
	case FrameKind::HostReentry:
		return true;
	case FrameKind::Invalid:
		return false;
	}
	return false;
}

/* Which committed frame kinds a given family is allowed to retire or preserve. */
bool family_accepts_top_kind(TxnFamily family, FrameKind kind)
{
	switch (family) {
	case TxnFamily::Return:
		return kind == FrameKind::Call68k || kind == FrameKind::Exception68k;
	case TxnFamily::MixedMode:
		return kind == FrameKind::MixedMode || kind == FrameKind::NativeExcursion;
	case TxnFamily::HostReentry:
		return kind == FrameKind::HostReentry;
	case TxnFamily::ContextSwitch:
		/* A context save/restore does not retire a lifetime; it must carry
		   the exact identity of whichever frame is current. */
		return frame_kind_valid(kind);
	case TxnFamily::ControlTransfer:
	case TxnFamily::Exception:
	case TxnFamily::Invalid:
		/* Entry families push a new frame; they never name an existing top. */
		return false;
	}
	return false;
}

}  // namespace

bool snapshot_bytes_equal(const BoundarySnapshot &a, const BoundarySnapshot &b)
{
	uint8_t image_a[kSnapshotImageBytes];
	uint8_t image_b[kSnapshotImageBytes];
	memset(image_a, 0, sizeof(image_a));
	memset(image_b, 0, sizeof(image_b));
	const size_t used_a = write_snapshot(a, image_a, sizeof(image_a));
	const size_t used_b = write_snapshot(b, image_b, sizeof(image_b));
	if (used_a > sizeof(image_a) || used_b > sizeof(image_b))
		return false;   /* truncated image cannot certify equality */
	return memcmp(image_a, image_b, sizeof(image_a)) == 0;
}

// ------------------------------------------------------------------- state

NkDrBoundaryState::NkDrBoundaryState()
	: initialized_(false), pending_present_(false), depth_(0),
	  next_txn_value_(1), generation_(0)
{
}

const ContextFrame &NkDrBoundaryState::top() const
{
	if (depth_ == 0)
		return root_;
	return frames_[depth_ - 1];
}

const ContextFrame *NkDrBoundaryState::frame_at(uint32_t index) const
{
	if (index >= depth_)
		return 0;
	return &frames_[index];
}

BoundaryStatus NkDrBoundaryState::initialize(const FrameClaim &root_claim)
{
	if (initialized_)
		return BoundaryStatus::AlreadyInitialized;
	if (!root_claim.id.valid() || !root_claim.owner.valid() ||
	    root_claim.producer_generation == 0 || !root_claim.current_stream.is_known())
		return BoundaryStatus::InvalidClaim;
	/* Same rule as a child frame: an unestablished root stack is carried as
	   Unknown and refused at use, not at admission. */
	ContextFrame root;
	root.id = root_claim.id;
	root.parent = FrameId();
	root.parent_generation = 0;
	root.producer_generation = root_claim.producer_generation;
	root.kind = FrameKind::Root68k;
	root.owner = root_claim.owner;
	root.current_stream = root_claim.current_stream;
	root.parent_stream = root_claim.parent_stream;
	root.target = root_claim.target;
	root.return_ref = root_claim.return_ref;
	root.stack = root_claim.stack;

	root_ = root;
	initialized_ = true;
	generation_ = 1;
	return BoundaryStatus::Ok;
}

BoundaryStatus NkDrBoundaryState::check_stageable(TxnId *out_id) const
{
	if (!initialized_)
		return BoundaryStatus::NotInitialized;
	if (pending_present_)
		return BoundaryStatus::TransactionAlreadyPending;
	if (out_id == 0)
		return BoundaryStatus::InvalidClaim;
	return BoundaryStatus::Ok;
}

BoundaryStatus NkDrBoundaryState::check_push_claim(const FrameClaim &claim) const
{
	if (!claim.id.valid() || !claim.owner.valid() || claim.producer_generation == 0 ||
	    !claim.current_stream.is_known() || !claim.target.is_known() ||
	    !claim.return_ref.is_known())
		return BoundaryStatus::InvalidClaim;
	/*
	 * An Unknown stack does NOT stop a lifetime from being tracked. It is
	 * carried, honestly Unknown, and refused at the point of use by
	 * stack_authority(). Requiring it here conflated "we know what this stack
	 * is" with "this lifetime happened", and only the first is a stack
	 * question. The d7b4 rule still holds in full: nothing here or later
	 * re-derives a realm from the numeric SP.
	 */
	if (depth_ >= static_cast<uint32_t>(kMaxBoundaryDepth))
		return BoundaryStatus::DepthOverflow;
	if (claim.id == top().id)
		return BoundaryStatus::SelfParent;
	if (claim.id == root_.id)
		return BoundaryStatus::DuplicateFrameId;
	for (uint32_t i = 0; i < depth_; ++i) {
		if (frames_[i].id == claim.id)
			return BoundaryStatus::DuplicateFrameId;
	}
	return BoundaryStatus::Ok;
}

BoundaryStatus NkDrBoundaryState::stage_push(TxnFamily family, TxnDirection direction,
                                             FrameKind kind, const FrameClaim &claim,
                                             TxnId *out_id)
{
	const BoundaryStatus stageable = check_stageable(out_id);
	if (!boundary_ok(stageable))
		return stageable;
	if (!frame_kind_valid(kind) || kind == FrameKind::Root68k)
		return BoundaryStatus::InvalidFrameKind;
	const BoundaryStatus claim_status = check_push_claim(claim);
	if (!boundary_ok(claim_status))
		return claim_status;

	BoundaryTxn txn;
	txn.id = TxnId::from_producer(next_txn_value_);
	txn.family = family;
	txn.phase = TxnPhase::Staged;
	txn.direction = direction;
	txn.effect = TxnEffect::PushFrame;
	txn.staged.id = claim.id;
	txn.staged.parent = top().id;
	txn.staged.parent_generation = generation_;
	txn.staged.producer_generation = claim.producer_generation;
	txn.staged.kind = kind;
	txn.staged.owner = claim.owner;
	txn.staged.current_stream = claim.current_stream;
	txn.staged.parent_stream = claim.parent_stream;
	txn.staged.target = claim.target;
	txn.staged.return_ref = claim.return_ref;
	txn.staged.stack = claim.stack;
	txn.expected_top = top().id;
	txn.expected_kind = top().kind;
	txn.parent_generation = generation_;

	pending_ = txn;
	pending_present_ = true;
	advance_txn_counter();
	*out_id = txn.id;
	return BoundaryStatus::Ok;
}

/*
 * The counter advances at stage time, so aborts consume ids too. Skipping 0 on
 * wrap keeps the identity doctrine intact: a default-constructed TxnId must
 * never match a live pending transaction.
 */
void NkDrBoundaryState::advance_txn_counter()
{
	++next_txn_value_;
	if (next_txn_value_ == 0)
		next_txn_value_ = 1;
}

BoundaryStatus NkDrBoundaryState::check_top_identity(FrameId expected_top,
                                                     FrameKind expected_kind) const
{
	if (!expected_top.valid())
		return BoundaryStatus::InvalidClaim;
	if (!frame_kind_valid(expected_kind))
		return BoundaryStatus::InvalidFrameKind;
	if (top().id != expected_top)
		return BoundaryStatus::LifoMismatch;
	if (top().kind != expected_kind)
		return BoundaryStatus::InvalidFrameKind;
	return BoundaryStatus::Ok;
}

BoundaryStatus NkDrBoundaryState::stage_nonpush(TxnFamily family, TxnDirection direction,
                                                TxnEffect effect, FrameId expected_top,
                                                FrameKind expected_kind,
                                                const ReturnRef &resumed_target,
                                                TxnId *out_id)
{
	const BoundaryStatus stageable = check_stageable(out_id);
	if (!boundary_ok(stageable))
		return stageable;
	if (!frame_kind_valid(expected_kind))
		return BoundaryStatus::InvalidFrameKind;
	if (!family_accepts_top_kind(family, expected_kind))
		return BoundaryStatus::FamilyMismatch;
	if (effect == TxnEffect::PopFrame && depth_ == 0)
		return BoundaryStatus::DepthUnderflow;
	const BoundaryStatus identity = check_top_identity(expected_top, expected_kind);
	if (!boundary_ok(identity))
		return identity;
	/* A resumed target is required for a retirement, because a frame retires
	   only after the resumed first fetch is authenticated. A context
	   save/restore carries no new resume point. */
	if (effect == TxnEffect::PopFrame && !resumed_target.is_known())
		return BoundaryStatus::InvalidClaim;

	BoundaryTxn txn;
	txn.id = TxnId::from_producer(next_txn_value_);
	txn.family = family;
	txn.phase = TxnPhase::Staged;
	txn.direction = direction;
	txn.effect = effect;
	txn.expected_top = expected_top;
	txn.expected_kind = expected_kind;
	txn.resumed_target = resumed_target;
	txn.parent_generation = generation_;

	pending_ = txn;
	pending_present_ = true;
	advance_txn_counter();
	*out_id = txn.id;
	return BoundaryStatus::Ok;
}

BoundaryStatus NkDrBoundaryState::stage_control_transfer(const FrameClaim &claim, TxnId *out_id)
{
	return stage_push(TxnFamily::ControlTransfer, TxnDirection::Enter,
	                  FrameKind::Call68k, claim, out_id);
}

BoundaryStatus NkDrBoundaryState::stage_exception(const FrameClaim &claim, TxnId *out_id)
{
	return stage_push(TxnFamily::Exception, TxnDirection::Enter,
	                  FrameKind::Exception68k, claim, out_id);
}

BoundaryStatus NkDrBoundaryState::stage_return(FrameId expected_top, FrameKind expected_kind,
                                               const ReturnRef &resumed_target, TxnId *out_id)
{
	return stage_nonpush(TxnFamily::Return, TxnDirection::Exit, TxnEffect::PopFrame,
	                     expected_top, expected_kind, resumed_target, out_id);
}

BoundaryStatus NkDrBoundaryState::stage_mixed_mode_enter(FrameKind kind,
                                                         const FrameClaim &claim,
                                                         TxnId *out_id)
{
	if (kind != FrameKind::MixedMode && kind != FrameKind::NativeExcursion)
		return BoundaryStatus::InvalidFrameKind;
	return stage_push(TxnFamily::MixedMode, TxnDirection::Enter, kind, claim, out_id);
}

BoundaryStatus NkDrBoundaryState::stage_mixed_mode_exit(FrameId expected_top,
                                                        FrameKind expected_kind,
                                                        const ReturnRef &resumed_target,
                                                        TxnId *out_id)
{
	return stage_nonpush(TxnFamily::MixedMode, TxnDirection::Exit, TxnEffect::PopFrame,
	                     expected_top, expected_kind, resumed_target, out_id);
}

BoundaryStatus NkDrBoundaryState::stage_host_reentry_enter(const FrameClaim &claim,
                                                           TxnId *out_id)
{
	return stage_push(TxnFamily::HostReentry, TxnDirection::Enter,
	                  FrameKind::HostReentry, claim, out_id);
}

BoundaryStatus NkDrBoundaryState::stage_host_reentry_exit(FrameId expected_top,
                                                          const ReturnRef &resumed_target,
                                                          TxnId *out_id)
{
	return stage_nonpush(TxnFamily::HostReentry, TxnDirection::Exit, TxnEffect::PopFrame,
	                     expected_top, FrameKind::HostReentry, resumed_target, out_id);
}

BoundaryStatus NkDrBoundaryState::stage_context_switch_save(FrameId expected_top,
                                                            FrameKind expected_kind,
                                                            TxnId *out_id)
{
	return stage_nonpush(TxnFamily::ContextSwitch, TxnDirection::Enter,
	                     TxnEffect::PreserveFrame, expected_top, expected_kind,
	                     ReturnRef::unknown(), out_id);
}

BoundaryStatus NkDrBoundaryState::stage_context_switch_restore(FrameId expected_top,
                                                               FrameKind expected_kind,
                                                               TxnId *out_id)
{
	return stage_nonpush(TxnFamily::ContextSwitch, TxnDirection::Exit,
	                     TxnEffect::PreserveFrame, expected_top, expected_kind,
	                     ReturnRef::unknown(), out_id);
}

BoundaryStatus NkDrBoundaryState::validate(TxnId id)
{
	if (!initialized_)
		return BoundaryStatus::NotInitialized;
	if (!pending_present_)
		return BoundaryStatus::NoPendingTransaction;
	if (pending_.id != id)
		return BoundaryStatus::UnknownTransactionId;
	if (pending_.phase != TxnPhase::Staged)
		return BoundaryStatus::PhaseMismatch;
	pending_.phase = TxnPhase::Validated;
	return BoundaryStatus::Ok;
}

BoundaryStatus NkDrBoundaryState::mark_operated(TxnId id)
{
	if (!initialized_)
		return BoundaryStatus::NotInitialized;
	if (!pending_present_)
		return BoundaryStatus::NoPendingTransaction;
	if (pending_.id != id)
		return BoundaryStatus::UnknownTransactionId;
	if (pending_.phase != TxnPhase::Validated)
		return BoundaryStatus::PhaseMismatch;
	pending_.phase = TxnPhase::Operated;
	return BoundaryStatus::Ok;
}

BoundaryStatus NkDrBoundaryState::commit(TxnId id, BoundaryReceipt *out_receipt)
{
	if (!initialized_)
		return BoundaryStatus::NotInitialized;
	if (!pending_present_)
		return BoundaryStatus::NoPendingTransaction;
	if (pending_.id != id)
		return BoundaryStatus::UnknownTransactionId;
	if (pending_.phase != TxnPhase::Operated)
		return BoundaryStatus::PhaseMismatch;
	if (out_receipt == 0)
		return BoundaryStatus::InvalidClaim;
	/*
	 * GenerationMismatch and ParentMismatch below are unreachable by
	 * construction TODAY: only one transaction may be pending, and commit()
	 * is the sole writer of depth_/generation_ after initialize(), so
	 * nothing can move underneath a pending transaction. They are kept as
	 * live re-validation rather than assertions because PR 6 onward adds
	 * real producers, and the ordering they protect is the whole point of
	 * post-operation commit. Mutation testing confirms no current input
	 * reaches them.
	 */
	if (pending_.parent_generation != generation_)
		return BoundaryStatus::GenerationMismatch;

	BoundaryReceipt receipt;
	receipt.txn = pending_.id;
	receipt.family = pending_.family;
	receipt.phase = TxnPhase::Committed;
	receipt.direction = pending_.direction;
	receipt.effect = pending_.effect;

	switch (pending_.effect) {
	case TxnEffect::PushFrame: {
		if (depth_ >= static_cast<uint32_t>(kMaxBoundaryDepth))
			return BoundaryStatus::DepthOverflow;
		if (top().id != pending_.staged.parent)
			return BoundaryStatus::ParentMismatch;
		if (pending_.staged.id == root_.id)
			return BoundaryStatus::DuplicateFrameId;
		for (uint32_t i = 0; i < depth_; ++i) {
			if (frames_[i].id == pending_.staged.id)
				return BoundaryStatus::DuplicateFrameId;
		}
		ContextFrame frame = pending_.staged;
		frame.committed_by = pending_.id;
		frames_[depth_] = frame;
		++depth_;
		receipt.frame = frame.id;
		receipt.frame_kind = frame.kind;
		break;
	}
	case TxnEffect::PopFrame: {
		if (depth_ == 0)
			return BoundaryStatus::DepthUnderflow;
		const BoundaryStatus identity =
			check_top_identity(pending_.expected_top, pending_.expected_kind);
		if (!boundary_ok(identity))
			return identity;
		receipt.frame = top().id;
		receipt.frame_kind = top().kind;
		--depth_;
		frames_[depth_] = ContextFrame();
		break;
	}
	case TxnEffect::PreserveFrame: {
		const BoundaryStatus identity =
			check_top_identity(pending_.expected_top, pending_.expected_kind);
		if (!boundary_ok(identity))
			return identity;
		receipt.frame = top().id;
		receipt.frame_kind = top().kind;
		break;
	}
	case TxnEffect::Invalid:
		return BoundaryStatus::FamilyMismatch;
	}

	++generation_;
	pending_ = BoundaryTxn();
	pending_present_ = false;

	receipt.depth_after = depth_;
	receipt.generation_after = generation_;
	*out_receipt = receipt;
	return BoundaryStatus::Ok;
}

BoundaryStatus NkDrBoundaryState::abort_pending(TxnId id)
{
	if (!initialized_)
		return BoundaryStatus::NotInitialized;
	if (!pending_present_)
		return BoundaryStatus::NoPendingTransaction;
	if (pending_.id != id)
		return BoundaryStatus::UnknownTransactionId;
	/* Nothing became visible, so the committed stack and the observer
	   generation are both left exactly as they were. */
	pending_ = BoundaryTxn();
	pending_present_ = false;
	return BoundaryStatus::Ok;
}

BoundaryStatus NkDrBoundaryState::censor_committed(BoundaryCensorReceipt *out_receipt)
{
	if (!initialized_)
		return BoundaryStatus::NotInitialized;
	if (pending_present_)
		return BoundaryStatus::TransactionAlreadyPending;
	if (out_receipt == 0)
		return BoundaryStatus::InvalidClaim;
	BoundaryCensorReceipt receipt;
	receipt.depth_before = depth_;
	receipt.generation_before = generation_;
	for (uint32_t i = 0; i < depth_; ++i)
		frames_[i] = ContextFrame();
	depth_ = 0;
	/* Censorship is a visible observer-state transition even at depth zero:
	 * old snapshots must not compare equal across an authority epoch. */
	++generation_;
	if (generation_ == 0)
		++generation_;
	receipt.depth_after = depth_;
	receipt.generation_after = generation_;
	*out_receipt = receipt;
	return BoundaryStatus::Ok;
}

StorageObservation NkDrBoundaryState::observe_restartable_data_storage_exception() const
{
	StorageObservation result;
	result.status = initialized_ ? BoundaryStatus::Ok : BoundaryStatus::NotInitialized;
	result.pending_present = pending_present_;
	result.pending_id = pending_.id;
	result.pending_phase = pending_.phase;
	return result;
}

StorageObservation NkDrBoundaryState::observe_restartable_instruction_storage_exception() const
{
	/* Deliberately the same observation as the data side. Neither carries an
	   address, a route, or a fault cause, so there is nothing for the two to
	   differ on; both exist only to say "delivery does not disturb the
	   pending transaction". Do not read this as a modelled ISI path. */
	return observe_restartable_data_storage_exception();
}

BoundaryStatus NkDrBoundaryState::stack_authority(FrameId frame, StackRef *out) const
{
	if (!initialized_)
		return BoundaryStatus::NotInitialized;
	if (out == 0 || !frame.valid())
		return BoundaryStatus::InvalidClaim;

	const ContextFrame *found = 0;
	if (root_.id == frame)
		found = &root_;
	for (uint32_t i = 0; i < depth_ && found == 0; ++i) {
		if (frames_[i].id == frame)
			found = &frames_[i];
	}
	if (found == 0)
		return BoundaryStatus::LifoMismatch;
	/* Refuse BEFORE writing anything: a caller that ignores the status must
	   not be left holding a reference it can mistake for authority. */
	if (!found->stack.is_known())
		return BoundaryStatus::StackOwnershipUnknown;
	*out = found->stack;
	return BoundaryStatus::Ok;
}

BoundarySnapshot NkDrBoundaryState::snapshot() const
{
	BoundarySnapshot s;
	s.initialized = initialized_;
	s.depth = depth_;
	s.next_txn_value = next_txn_value_;
	s.generation = generation_;
	s.root = root_;
	for (int i = 0; i < kMaxBoundaryDepth; ++i)
		s.frames[i] = frames_[i];
	s.pending_present = pending_present_;
	s.pending = pending_;
	return s;
}

}  // namespace nkdr
}  // namespace newsheep
