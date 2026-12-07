/*
 * nk_dr_boundary_state.hpp - Observer-only typed NanoKernel/DR boundary state.
 *
 * This contract records what an observer *claims* about a DR call, exception,
 * MixedMode, context, or host-reentry lifetime.  It is emulator metadata only.
 * A well-formed state, a complete event sequence, or a committed frame never
 * authorizes an address, a stack, a translation, a guest operation, an
 * exception delivery, a context switch, or a host re-entry.  Production seam
 * adoption is a separate change that must bring its own authenticated
 * producers and commit ordering.
 *
 * The header is deliberately standalone: it includes nothing from the CPU,
 * register layout, JIT, VM, MMU, or host-service layers, and nothing from
 * guest_address.hpp.  Keeping it free of TranslationWitness, resolved physical
 * addresses, host pointers, and access callbacks is what prevents observer
 * metadata from quietly becoming an authority layer.  It is also why the state
 * lives outside powerpc_cpu/powerpc_registers: those layouts are baked into
 * emitted JIT code and a metadata field there is a stale-object crash waiting
 * to happen (#1006).
 *
 * Refs #1081. Part of #1036.
 */
#ifndef NK_DR_BOUNDARY_STATE_HPP
#define NK_DR_BOUNDARY_STATE_HPP

#include <stdint.h>
#include <stddef.h>

namespace newsheep {
namespace nkdr {

/*
 * Every enumeration reserves 0 for the invalid/unknown case, and no success
 * value is ever 0.  A zero-initialized or default-constructed object therefore
 * fails closed instead of silently meaning "valid, resolved, allowed".
 */

enum class FrameKind : uint8_t {
	Invalid = 0,
	Root68k,
	Call68k,
	Exception68k,
	MixedMode,
	NativeExcursion,
	HostReentry
};

/* Realm of the object a reference names. Never inferred from a number. */
enum class StreamRealm : uint8_t {
	Unknown = 0,
	MachinePhysical,
	Effective,
	DrPrivate
};

/* How the bits are represented, which is not a durable access realm. */
enum class RefEncoding : uint8_t {
	Unknown = 0,
	RealmNative,
	MachinePointer
};

enum class RefKind : uint8_t {
	Unknown = 0,
	Stream,
	Target,
	Return,
	Stack
};

/*
 * Known means a producer or bank-switch seam established the claim.  The
 * #1006 d7b4 supervisor ISP is the required negative example: it had neither a
 * direct architectural mapping nor a unique current inverse owner, so it stays
 * Unknown.  Absence of an Effective owner is not positive authority for
 * MachinePhysical, and no API in this header can promote Unknown to Known.
 */
enum class ClaimState : uint8_t {
	Unknown = 0,
	Known
};

enum class TxnFamily : uint8_t {
	Invalid = 0,
	ControlTransfer,
	Exception,
	Return,
	MixedMode,
	ContextSwitch,
	HostReentry
};

/*
 * stage -> validate -> operate -> commit.  Committed is only ever reported on
 * a receipt; the state machine consumes the pending transaction at commit
 * rather than retaining a transaction that claims to have already happened.
 */
enum class TxnPhase : uint8_t {
	Invalid = 0,
	Staged,
	Validated,
	Operated,
	Committed
};

/*
 * Direction is named by the staging entry point (enter/exit, save/restore).
 * A caller can never select a generic push or pop: the effect below is derived
 * from (family, direction) inside the state machine.
 */
enum class TxnDirection : uint8_t {
	Invalid = 0,
	Enter,
	Exit
};

enum class TxnEffect : uint8_t {
	Invalid = 0,
	PushFrame,
	PopFrame,
	PreserveFrame
};

/* Ok is 1, so a zeroed status is never success. */
enum class BoundaryStatus : uint8_t {
	Invalid = 0,
	Ok,
	NotInitialized,
	AlreadyInitialized,
	TransactionAlreadyPending,
	NoPendingTransaction,
	UnknownTransactionId,
	PhaseMismatch,
	FamilyMismatch,
	InvalidFrameKind,
	InvalidClaim,
	StackOwnershipUnknown,
	DepthOverflow,
	DepthUnderflow,
	DuplicateFrameId,
	SelfParent,
	/* Invariant re-validation at commit: unreachable while exactly one
	   transaction may be pending, kept live for the PR 6 producers. */
	ParentMismatch,
	LifoMismatch,
	GenerationMismatch
};

inline bool boundary_ok(BoundaryStatus status)
{
	return status == BoundaryStatus::Ok;
}

/*
 * Strong identity. The tag makes FrameId, TxnId, OwnerId, and ProducerId
 * mutually non-convertible, and the value constructor is named rather than
 * implicit so a raw integer can never drift into an identity slot.
 */
template <class Tag>
class StrongId {
public:
	StrongId() : value_(0) { }

	static StrongId from_producer(uint32_t value)
	{
		StrongId id;
		id.value_ = value;
		return id;
	}

	uint32_t value() const { return value_; }
	bool valid() const { return value_ != 0; }

	bool operator==(const StrongId &other) const { return value_ == other.value_; }
	bool operator!=(const StrongId &other) const { return value_ != other.value_; }

private:
	uint32_t value_;
};

struct FrameIdTag;
struct TxnIdTag;
struct OwnerIdTag;
struct ProducerIdTag;

typedef StrongId<FrameIdTag> FrameId;
typedef StrongId<TxnIdTag> TxnId;
typedef StrongId<OwnerIdTag> OwnerId;
typedef StrongId<ProducerIdTag> ProducerId;

/*
 * A typed observer reference. RefKind is a template parameter so a StackRef
 * cannot be passed where a TargetRef belongs; the LIFO inherits stack
 * authority instead of re-deriving it from a later numeric SP.
 *
 * There is deliberately no accessor returning the named object's address: this
 * type carries identity and provenance, never operands.
 */
template <RefKind K>
class TypedRef {
public:
	TypedRef()
		: realm_(StreamRealm::Unknown), encoding_(RefEncoding::Unknown),
		  state_(ClaimState::Unknown), producer_(), owner_(), generation_(0)
	{
	}

	static TypedRef unknown() { return TypedRef(); }

	/*
	 * Fails closed to Unknown rather than reporting an error, so an
	 * incomplete claim can never be laundered into a Known reference by
	 * ignoring a return code.
	 */
	static TypedRef known(StreamRealm realm, RefEncoding encoding,
	                      ProducerId producer, OwnerId owner, uint64_t generation)
	{
		TypedRef ref;
		if (realm == StreamRealm::Unknown ||
		    encoding == RefEncoding::Unknown ||
		    !producer.valid() || !owner.valid() || generation == 0)
			return ref;
		ref.realm_ = realm;
		ref.encoding_ = encoding;
		ref.state_ = ClaimState::Known;
		ref.producer_ = producer;
		ref.owner_ = owner;
		ref.generation_ = generation;
		return ref;
	}

	static RefKind kind() { return K; }

	StreamRealm realm() const { return realm_; }
	RefEncoding encoding() const { return encoding_; }
	ClaimState state() const { return state_; }
	ProducerId producer() const { return producer_; }
	OwnerId owner() const { return owner_; }
	uint64_t generation() const { return generation_; }
	bool is_known() const { return state_ == ClaimState::Known; }

	bool same_claim(const TypedRef &other) const
	{
		return realm_ == other.realm_ && encoding_ == other.encoding_ &&
		       state_ == other.state_ && producer_ == other.producer_ &&
		       owner_ == other.owner_ && generation_ == other.generation_;
	}

private:
	StreamRealm realm_;
	RefEncoding encoding_;
	ClaimState state_;
	ProducerId producer_;
	OwnerId owner_;
	uint64_t generation_;
};

typedef TypedRef<RefKind::Stream> StreamRef;
typedef TypedRef<RefKind::Target> TargetRef;
typedef TypedRef<RefKind::Return> ReturnRef;
typedef TypedRef<RefKind::Stack> StackRef;

enum { kMaxBoundaryDepth = 8 };

/*
 * What an authenticated producer claims about one lifetime. Default-constructed
 * is invalid. producer_generation identifies that producer's incarnation; it
 * is not an MMU generation or evidence that any numeric address is translated.
 */
struct FrameClaim {
	FrameClaim() : id(), owner(), producer_generation(0) { }

	FrameId id;
	OwnerId owner;
	uint64_t producer_generation;
	StreamRef current_stream;
	StreamRef parent_stream;
	TargetRef target;
	ReturnRef return_ref;
	StackRef stack;
};

struct ContextFrame {
	ContextFrame()
		: id(), parent(), parent_generation(0), producer_generation(0),
		  kind(FrameKind::Invalid), committed_by()
	{
	}

	FrameId id;
	FrameId parent;
	uint64_t parent_generation;
	/* Authenticated producer incarnation only; never translation authority. */
	uint64_t producer_generation;
	FrameKind kind;
	OwnerId owner;
	StreamRef current_stream;
	StreamRef parent_stream;
	TargetRef target;
	ReturnRef return_ref;
	StackRef stack;
	TxnId committed_by;

	bool same_frame(const ContextFrame &other) const;
};

struct BoundaryTxn {
	BoundaryTxn()
		: id(), family(TxnFamily::Invalid), phase(TxnPhase::Invalid),
		  direction(TxnDirection::Invalid), effect(TxnEffect::Invalid),
		  expected_top(), expected_kind(FrameKind::Invalid),
		  parent_generation(0)
	{
	}

	TxnId id;
	TxnFamily family;
	TxnPhase phase;
	TxnDirection direction;
	TxnEffect effect;
	ContextFrame staged;       /* frame image for a PushFrame effect */
	FrameId expected_top;      /* exact identity required by Pop/Preserve */
	FrameKind expected_kind;
	ReturnRef resumed_target;
	uint64_t parent_generation;

	bool same_txn(const BoundaryTxn &other) const;
};

struct BoundaryReceipt {
	BoundaryReceipt()
		: txn(), family(TxnFamily::Invalid), phase(TxnPhase::Invalid),
		  direction(TxnDirection::Invalid), effect(TxnEffect::Invalid),
		  frame(), frame_kind(FrameKind::Invalid), depth_after(0),
		  generation_after(0)
	{
	}

	TxnId txn;
	TxnFamily family;
	TxnPhase phase;            /* Committed on success, and only there */
	TxnDirection direction;
	TxnEffect effect;
	FrameId frame;
	FrameKind frame_kind;
	uint32_t depth_after;
	uint64_t generation_after;
};

struct BoundaryCensorReceipt {
	BoundaryCensorReceipt()
		: depth_before(0), depth_after(0), generation_before(0),
		  generation_after(0) { }
	uint32_t depth_before, depth_after;
	uint64_t generation_before, generation_after;
};

/*
 * Full-state parity image. snapshot_bytes_equal() serializes both images
 * field by field into a zeroed buffer before comparing, because comparing the
 * struct object representations directly would compare unspecified padding.
 * snapshot_fields_equal() is the independent second method. The generation
 * counter alone is never authority - it is one field of the comparison.
 */
struct BoundarySnapshot {
	BoundarySnapshot()
		: initialized(false), depth(0), next_txn_value(0), generation(0),
		  pending_present(false)
	{
	}

	bool initialized;
	uint32_t depth;
	uint32_t next_txn_value;
	uint64_t generation;
	ContextFrame root;
	ContextFrame frames[kMaxBoundaryDepth];
	bool pending_present;
	BoundaryTxn pending;
};

bool snapshot_fields_equal(const BoundarySnapshot &a, const BoundarySnapshot &b);
bool snapshot_bytes_equal(const BoundarySnapshot &a, const BoundarySnapshot &b);

/* Result of observing a restartable PPC storage exception. */
struct StorageObservation {
	StorageObservation()
		: status(BoundaryStatus::Invalid), pending_present(false),
		  pending_id(), pending_phase(TxnPhase::Invalid)
	{
	}

	BoundaryStatus status;
	bool pending_present;
	TxnId pending_id;
	TxnPhase pending_phase;
};

class NkDrBoundaryState {
public:
	NkDrBoundaryState();

	/* Empty until a root claim is admitted; every operation fails closed. */
	BoundaryStatus initialize(const FrameClaim &root_claim);
	bool initialized() const { return initialized_; }

	uint32_t depth() const { return depth_; }
	uint64_t generation() const { return generation_; }
	bool has_pending() const { return pending_present_; }
	const BoundaryTxn &pending() const { return pending_; }
	const ContextFrame &root() const { return root_; }
	const ContextFrame &top() const;
	const ContextFrame *frame_at(uint32_t index) const;

	/*
	 * Staging entry points name the semantic event. There is no generic
	 * push/pop, so a caller cannot pick a direction the seam did not have.
	 * Each returns the minted TxnId through out_id on success only.
	 */
	BoundaryStatus stage_control_transfer(const FrameClaim &claim, TxnId *out_id);
	BoundaryStatus stage_exception(const FrameClaim &claim, TxnId *out_id);
	BoundaryStatus stage_return(FrameId expected_top, FrameKind expected_kind,
	                            const ReturnRef &resumed_target, TxnId *out_id);
	BoundaryStatus stage_mixed_mode_enter(FrameKind kind, const FrameClaim &claim,
	                                      TxnId *out_id);
	BoundaryStatus stage_mixed_mode_exit(FrameId expected_top, FrameKind expected_kind,
	                                     const ReturnRef &resumed_target, TxnId *out_id);
	BoundaryStatus stage_host_reentry_enter(const FrameClaim &claim, TxnId *out_id);
	BoundaryStatus stage_host_reentry_exit(FrameId expected_top,
	                                       const ReturnRef &resumed_target, TxnId *out_id);
	BoundaryStatus stage_context_switch_save(FrameId expected_top, FrameKind expected_kind,
	                                         TxnId *out_id);
	BoundaryStatus stage_context_switch_restore(FrameId expected_top, FrameKind expected_kind,
	                                            TxnId *out_id);

	BoundaryStatus validate(TxnId id);
	BoundaryStatus mark_operated(TxnId id);
	BoundaryStatus commit(TxnId id, BoundaryReceipt *out_receipt);

	/*
	 * The only way to drop a pending transaction without committing it.
	 * It preserves the committed frame stack and does not advance the
	 * observer generation, because nothing became visible.
	 */
	BoundaryStatus abort_pending(TxnId id);

	/*
	 * Revoke every committed child lifetime after an external authority epoch
	 * is lost. This is censorship, not a sequence of successful returns: it
	 * emits no BoundaryReceipt and cannot increment a consumer's pop count.
	 * A pending transaction is refused byte-identically so its owner must first
	 * abort the exact TxnId rather than silently losing an in-flight effect.
	 */
	BoundaryStatus censor_committed(BoundaryCensorReceipt *out_receipt);

	/*
	 * A restartable PPC DSI/ISI is architectural CPU exception delivery,
	 * not a nested DR transaction and not an implicit abort. These are
	 * const so the compiler, not a test, guarantees the pending
	 * transaction stays byte-identical across the observation.
	 */
	StorageObservation observe_restartable_data_storage_exception() const;
	StorageObservation observe_restartable_instruction_storage_exception() const;

	/*
	 * Stack authority, asked at the POINT OF USE rather than at frame
	 * admission (#1084). Returns StackOwnershipUnknown, and writes nothing,
	 * when the named frame's stack was never established.
	 *
	 * Admission used to require a Known StackRef, which is stronger than the
	 * architecture asks for and made its own sequencing impossible: tracking a
	 * call/return lifetime does not need stack authority, only USING the stack
	 * does. The RFC's rule is that stack authority is established at a producer
	 * or bank-switch seam and inherited through the frame LIFO, and that a
	 * numeric SP may never RE-DERIVE it. Carrying an honestly Unknown claim
	 * through the LIFO is the opposite of re-derivation -- it is the fail-closed
	 * representation, and "stop" means stop the access, not stop the ledger.
	 *
	 * The forgery this must never become is a consumer obtaining stack
	 * authority from an Unknown-stack frame. That is structurally impossible:
	 * a StackRef exposes no address, nothing promotes Unknown to Known, and
	 * this query refuses before returning one.
	 */
	BoundaryStatus stack_authority(FrameId frame, StackRef *out) const;

	BoundarySnapshot snapshot() const;

private:
	BoundaryStatus stage_push(TxnFamily family, TxnDirection direction, FrameKind kind,
	                          const FrameClaim &claim, TxnId *out_id);
	BoundaryStatus stage_nonpush(TxnFamily family, TxnDirection direction, TxnEffect effect,
	                             FrameId expected_top, FrameKind expected_kind,
	                             const ReturnRef &resumed_target, TxnId *out_id);
	BoundaryStatus check_push_claim(const FrameClaim &claim) const;
	BoundaryStatus check_top_identity(FrameId expected_top, FrameKind expected_kind) const;
	BoundaryStatus check_stageable(TxnId *out_id) const;
	void advance_txn_counter();

	bool initialized_;
	bool pending_present_;
	uint32_t depth_;
	uint32_t next_txn_value_;
	uint64_t generation_;
	ContextFrame root_;
	ContextFrame frames_[kMaxBoundaryDepth];
	BoundaryTxn pending_;
};

}  // namespace nkdr
}  // namespace newsheep

#endif  /* NK_DR_BOUNDARY_STATE_HPP */
