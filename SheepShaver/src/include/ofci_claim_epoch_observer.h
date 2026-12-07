#ifndef NS_OFCI_CLAIM_EPOCH_OBSERVER_H
#define NS_OFCI_CLAIM_EPOCH_OBSERVER_H
#include <stdint.h>
enum OfciClaimSpanKind { OFCI_CLAIM_DIRECT_OCCUPIED=1, OFCI_CLAIM_DIRECT_RESERVED=2 };
enum OfciClaimEpoch { OFCI_CLAIM_BIRTH=0, OFCI_CLAIM_PUBLISH, OFCI_CLAIM_ATA856, OFCI_CLAIM_EXIT, OFCI_CLAIM_EPOCH_COUNT };
typedef bool (*OfciClaimReadByte)(void *,uint32_t,uint8_t *);
enum { OFCI_CLAIM_MAX_SPANS=128, OFCI_CLAIM_MAX_SCHEDULED_HASH_BYTES=16*1024*1024,
    /* #1166 Phase 1: bound on distinct guest-`claim`-admission events re-hashed
     * as intermediate snapshots (one round per NEW claim admission, covering
     * every span already on record, not just the new one). The measured
     * capacity-complete run (I1166-OFCI-CLAIM-EPOCH.md, 2026-09-04) observed 34
     * claims; 48 keeps ~41% headroom above that without inflating the observer
     * struct materially (this is a per-span array, so cost is spans*this*
     * sizeof(OfciClaimEpochHash) -- kept well under 256 KiB). A run that exceeds
     * this cap does not fail: further rounds are skipped and counted in
     * rejected_intermediate_overflow, so the gap is visible, not silent. */
    OFCI_CLAIM_MAX_INTERMEDIATE=48 };
struct OfciClaimEpochHash { uint64_t sequence,fnv1a,duration_ns; uint32_t bytes_read,read_failures; bool valid; };
struct OfciClaimObservedSpan { uint32_t id,lo; uint64_t hi; OfciClaimSpanKind kind; OfciClaimEpochHash epoch[OFCI_CLAIM_EPOCH_COUNT];
    /* #1166 Phase 1 (additive, observational only -- does not affect the
     * existing 4-epoch BIRTH/PUBLISH/ATA856/EXIT semantics above): one hash per
     * claim-admission round, re-taken for every already-admitted span each time
     * a NEW claim is admitted. birth_ordinal is the admission round this span
     * itself was born in (its own intermediate[birth_ordinal] duplicates
     * epoch[OFCI_CLAIM_BIRTH] by construction); ordinals before birth_ordinal
     * are never written and must not be read as a measurement. */
    OfciClaimEpochHash intermediate[OFCI_CLAIM_MAX_INTERMEDIATE]; uint32_t birth_ordinal; };
struct OfciClaimAtaLedger { uint64_t seen,ordinal; uint32_t lba; uint8_t command,seccount,status,error; bool valid; };
struct OfciClaimEpochObserver { OfciClaimReadByte reader; void *opaque; OfciClaimObservedSpan spans[OFCI_CLAIM_MAX_SPANS]; uint32_t span_count,rejected_overflow,rejected_wrap,rejected_budget,mmu_metadata_count; uint64_t scheduled_bytes; OfciClaimAtaLedger ata856;
    /* #1166 Phase 1: how many claim-admission rounds have been taken so far
     * (bounded by OFCI_CLAIM_MAX_INTERMEDIATE; see rejected_intermediate_overflow
     * for rounds that were skipped past the cap) -- additive, does not touch
     * admission/claim logic or the existing epoch fields. */
    uint32_t admission_count, rejected_intermediate_overflow; };
/* Serialized emulation-thread ownership. Reset/configure before teardown of the
 * reader's context; neither snapshots nor the exit report tolerate concurrent
 * mutation or a dangling reader opaque. */
void ofci_claim_epoch_init(OfciClaimEpochObserver *,OfciClaimReadByte,void *);
bool ofci_claim_epoch_add_direct(OfciClaimEpochObserver *,uint32_t,uint32_t,uint32_t,OfciClaimSpanKind);
bool ofci_claim_epoch_add_direct_claim(OfciClaimEpochObserver *,uint32_t,uint32_t,uint32_t);
void ofci_claim_epoch_note_mmu_metadata(OfciClaimEpochObserver *);
void ofci_claim_epoch_snapshot(OfciClaimEpochObserver *,OfciClaimEpoch);
uint64_t ofci_claim_epoch_next_sequence(void);
bool ofci_claim_epoch_enabled(void);
void ofci_claim_epoch_configure(OfciClaimReadByte,void *);
void ofci_claim_epoch_reset(void);
void ofci_claim_epoch_reset_producers(void);
uint32_t ofci_claim_epoch_next_claim_id(void);
bool ofci_claim_epoch_add_claim(uint32_t,uint32_t,uint32_t);
void ofci_claim_epoch_note_mmu(void);
void ofci_claim_epoch_take(OfciClaimEpoch);
void ofci_claim_epoch_ata_terminal(uint64_t,uint8_t,uint8_t,uint32_t,uint8_t,uint8_t);
const OfciClaimEpochObserver *ofci_claim_epoch_state(void);
#endif
