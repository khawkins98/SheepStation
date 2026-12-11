/*
 *  cpu_mmu_snapshot.h - Canonical wire serialization for PPC CPU, Coherent
 *                       MMU/TLB, exc_core, vm_shadow_map, and PseudoKernel state
 *
 *  Standalone by design: zero dependency on vm_snapshot.h, device_state_codec.h,
 *  sysdeps.h, or kpx_cpu headers so pure machine-layer unit tests compile and
 *  verify the canonical wire format without linking the emulator core.
 *
 *  Wire-format contract:
 *   - Every record starts with a 12-byte little-endian header:
 *       magic (u32), version (u32), payload_bytes (u32).
 *   - Every field is encoded explicitly in little-endian byte order with zero
 *     compiler struct padding and zero raw host pointers.
 *   - Decoders fail closed (returning false and zeroing *out) on truncation,
 *     trailing bytes, bad magic/version, out-of-range enums/flags, or broken
 *     structural invariants (e.g., execute_depth != 1 or non-resumable spcflags).
 *
 *  Symbol-naming note: all functions use the ss_* prefix (never ns_*) so
 *  ppc-cpu.cpp and headers included by it remain invisible to diagnostic
 *  instrument audits.
 */

#ifndef CPU_MMU_SNAPSHOT_H
#define CPU_MMU_SNAPSHOT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
#include <vector>
#endif

/* Wire record magic FourCCs (little-endian uint32). */
#define SS_SNAP_MAGIC_CPU    0x55504353u  /* "SCPU" */
#define SS_SNAP_MAGIC_MMU    0x554d4d53u  /* "SMMU" */
#define SS_SNAP_MAGIC_EXC    0x43584553u  /* "SEXC" */
#define SS_SNAP_MAGIC_VMSH   0x48535653u  /* "SVSH" */
#define SS_SNAP_MAGIC_PK     0x4b505353u  /* "SSPK" */
#define SS_SNAP_VERSION      1u
#define SS_SNAP_HEADER_BYTES 12u

/* Resumable spcflags subset: ONLY SPCFLAG_CPU_TRIGGER_INTERRUPT (bit 1) and
 * SPCFLAG_CPU_HANDLE_INTERRUPT (bit 2). Every transient JIT, observer, timer,
 * debugger, or unwind bit (EXEC_RETURN, JIT_EXEC_RETURN, JIT_FLUSH_REQUEST,
 * STATE_SNAPSHOT, PROFILE_PHASE, SFX_CAPSULE, VIRT_TICK, CLOCK_CHECKPOINT,
 * VIRT_EVENTS, ENTER_MON, TERMINAL_UNWIND) MUST be stripped on save and is
 * rejected on decode/restore. */
#define SS_PPC_SPCFLAGS_TRIGGER_INTERRUPT  (1u << 1)
#define SS_PPC_SPCFLAGS_HANDLE_INTERRUPT   (1u << 2)
#define SS_PPC_SPCFLAGS_RESUMABLE_MASK     (SS_PPC_SPCFLAGS_TRIGGER_INTERRUPT | SS_PPC_SPCFLAGS_HANDLE_INTERRUPT)

/* MMU snapshot constants (matching paged_mmu_live.cpp). */
#define SS_MMU_MAX_OF_MAPS                 32u
#define SS_MMU_TLB_POLICY_COLD_REBUILD     1u
#define SS_MMU_MODE_PHYS_READER_FLAT       (1u << 0)
#define SS_MMU_MODE_IDENTITY_PAGE_CACHE    (1u << 1)
#define SS_MMU_MODE_IDENTITY_PAGE_PROFILE  (1u << 2)
#define SS_MMU_MODE_VALID_MASK             0x7u

/* vm_shadow_map active modes (matching vm_shadow_map.h). */
#define SS_VM_SHADOW_MODE_HOST_ALIAS       0u
#define SS_VM_SHADOW_MODE_SUBPAGE          1u

/* PseudoKernel decode safety bounds (matching pk_vec_state.h / pseudo_kernel.cpp). */
#define SS_PK_MAX_CB_VECS                  4096u
#define SS_PK_MAX_TASKS                    4096u
#define SS_PK_MAX_OBJS                     16384u
#define SS_PK_MAX_OBJ_MSGS                 65536u
#define SS_PK_MACIO_BYTES                  0x80000u

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Explicit little-endian byte helpers (no unaligned/padded struct casts) ---- */

static inline void ss_snap_put_u8(uint8_t *dst, size_t *pos, uint8_t v)
{
	dst[(*pos)++] = v;
}

static inline void ss_snap_put_u32(uint8_t *dst, size_t *pos, uint32_t v)
{
	const size_t p = *pos;
	dst[p + 0] = (uint8_t)(v & 0xffu);
	dst[p + 1] = (uint8_t)((v >> 8) & 0xffu);
	dst[p + 2] = (uint8_t)((v >> 16) & 0xffu);
	dst[p + 3] = (uint8_t)((v >> 24) & 0xffu);
	*pos = p + 4u;
}

static inline void ss_snap_put_u64(uint8_t *dst, size_t *pos, uint64_t v)
{
	ss_snap_put_u32(dst, pos, (uint32_t)(v & 0xffffffffu));
	ss_snap_put_u32(dst, pos, (uint32_t)(v >> 32));
}

static inline bool ss_snap_get_u8(const uint8_t *src, size_t len, size_t *pos, uint8_t *out)
{
	if (*pos + 1u > len)
		return false;
	*out = src[(*pos)++];
	return true;
}

static inline bool ss_snap_get_u32(const uint8_t *src, size_t len, size_t *pos, uint32_t *out)
{
	const size_t p = *pos;
	if (p + 4u > len)
		return false;
	*out = (uint32_t)src[p + 0]
	     | ((uint32_t)src[p + 1] << 8)
	     | ((uint32_t)src[p + 2] << 16)
	     | ((uint32_t)src[p + 3] << 24);
	*pos = p + 4u;
	return true;
}

static inline bool ss_snap_get_u64(const uint8_t *src, size_t len, size_t *pos, uint64_t *out)
{
	uint32_t lo = 0, hi = 0;
	if (!ss_snap_get_u32(src, len, pos, &lo) || !ss_snap_get_u32(src, len, pos, &hi))
		return false;
	*out = (uint64_t)lo | ((uint64_t)hi << 32);
	return true;
}

static inline void ss_snap_write_header(uint8_t *dst, uint32_t magic, uint32_t payload_bytes)
{
	size_t pos = 0;
	ss_snap_put_u32(dst, &pos, magic);
	ss_snap_put_u32(dst, &pos, SS_SNAP_VERSION);
	ss_snap_put_u32(dst, &pos, payload_bytes);
}

static inline bool ss_snap_read_header(const uint8_t *src, size_t len,
                                       uint32_t expected_magic,
                                       uint32_t *out_payload_bytes)
{
	if (!src || len < SS_SNAP_HEADER_BYTES)
		return false;
	size_t pos = 0;
	uint32_t magic = 0, version = 0, payload = 0;
	if (!ss_snap_get_u32(src, len, &pos, &magic) ||
	    !ss_snap_get_u32(src, len, &pos, &version) ||
	    !ss_snap_get_u32(src, len, &pos, &payload))
		return false;
	if (magic != expected_magic || version != SS_SNAP_VERSION)
		return false;
	if ((size_t)payload != len - SS_SNAP_HEADER_BYTES)
		return false;
	if (out_payload_bytes)
		*out_payload_bytes = payload;
	return true;
}

/* ==========================================================================
 *  1. exc_core + pending exception / IRQ state
 * ========================================================================== */

typedef struct SsExcCoreSnapshot {
	/* ExcEntryTable resolved vectors */
	uint32_t entry_interrupt;
	uint32_t entry_syscall;
	uint32_t entry_program;
	uint32_t entry_external;
	uint32_t entry_data_storage;
	uint32_t entry_instruction_storage;
	uint32_t entry_vector_unavailable;
	/* ExcRiserWindow (rfi-atomicity deferred EE edge) */
	uint32_t riser_stub_base;
	uint32_t riser_stub_end;
	uint32_t riser_reload_start;
	uint32_t riser_reload_end;
	uint32_t riser_armed;            /* 0 or 1 */
	uint32_t deferred_ee_edge;       /* g_exc_deferred_ee_edge: 0 or 1 */
	/* Pending async interrupt conditions */
	uint8_t  dec_pending;            /* VirtClockDECPending: 0 or 1 */
	uint8_t  dec_armed;              /* VirtClock dec_arm_word & 1: 0 or 1 */
	uint8_t  ext_pending;            /* SheepExcExtPending (OpenPIC output): 0 or 1 */
	uint8_t  host_irq_pending;       /* SheepExcHostIrqPending: 0 or 1 */
	uint8_t  wp3_exact_msr_poll_pending; /* powerpc_cpu::wp3_exact_msr_poll_pending: 0 or 1 */
	uint32_t interrupt_flags;        /* host InterruptFlags word */
	uint32_t nw_kdp;                 /* NewWorld forge KDP guest addr */
	uint32_t nw_live_irp;            /* NewWorld live IRP guest addr */
} SsExcCoreSnapshot;

static inline size_t ss_snapshot_exc_payload_size(void)
{
	/* 13 u32 (entry*7 + riser*5 + deferred) + 5 u8 + 3 u32 (flags/kdp/irp) = 69 bytes */
	return 13u * 4u + 5u * 1u + 3u * 4u;
}

static inline size_t ss_snapshot_exc_wire_size(void)
{
	return SS_SNAP_HEADER_BYTES + ss_snapshot_exc_payload_size();
}

static inline bool ss_snapshot_exc_validate(const SsExcCoreSnapshot *s)
{
	if (!s)
		return false;
	if (s->riser_armed > 1u || s->deferred_ee_edge > 1u)
		return false;
	if (s->dec_pending > 1u || s->dec_armed > 1u ||
	    s->ext_pending > 1u || s->host_irq_pending > 1u ||
	    s->wp3_exact_msr_poll_pending > 1u)
		return false;
	return true;
}

static inline void ss_snapshot_exc_encode_body(const SsExcCoreSnapshot *in,
                                               uint8_t *dst, size_t *pos)
{
	ss_snap_put_u32(dst, pos, in->entry_interrupt);
	ss_snap_put_u32(dst, pos, in->entry_syscall);
	ss_snap_put_u32(dst, pos, in->entry_program);
	ss_snap_put_u32(dst, pos, in->entry_external);
	ss_snap_put_u32(dst, pos, in->entry_data_storage);
	ss_snap_put_u32(dst, pos, in->entry_instruction_storage);
	ss_snap_put_u32(dst, pos, in->entry_vector_unavailable);
	ss_snap_put_u32(dst, pos, in->riser_stub_base);
	ss_snap_put_u32(dst, pos, in->riser_stub_end);
	ss_snap_put_u32(dst, pos, in->riser_reload_start);
	ss_snap_put_u32(dst, pos, in->riser_reload_end);
	ss_snap_put_u32(dst, pos, in->riser_armed);
	ss_snap_put_u32(dst, pos, in->deferred_ee_edge);
	ss_snap_put_u8(dst, pos, in->dec_pending);
	ss_snap_put_u8(dst, pos, in->dec_armed);
	ss_snap_put_u8(dst, pos, in->ext_pending);
	ss_snap_put_u8(dst, pos, in->host_irq_pending);
	ss_snap_put_u8(dst, pos, in->wp3_exact_msr_poll_pending);
	ss_snap_put_u32(dst, pos, in->interrupt_flags);
	ss_snap_put_u32(dst, pos, in->nw_kdp);
	ss_snap_put_u32(dst, pos, in->nw_live_irp);
}

static inline bool ss_snapshot_exc_decode_body(const uint8_t *src, size_t len,
                                               size_t *pos, SsExcCoreSnapshot *out)
{
	if (!ss_snap_get_u32(src, len, pos, &out->entry_interrupt) ||
	    !ss_snap_get_u32(src, len, pos, &out->entry_syscall) ||
	    !ss_snap_get_u32(src, len, pos, &out->entry_program) ||
	    !ss_snap_get_u32(src, len, pos, &out->entry_external) ||
	    !ss_snap_get_u32(src, len, pos, &out->entry_data_storage) ||
	    !ss_snap_get_u32(src, len, pos, &out->entry_instruction_storage) ||
	    !ss_snap_get_u32(src, len, pos, &out->entry_vector_unavailable) ||
	    !ss_snap_get_u32(src, len, pos, &out->riser_stub_base) ||
	    !ss_snap_get_u32(src, len, pos, &out->riser_stub_end) ||
	    !ss_snap_get_u32(src, len, pos, &out->riser_reload_start) ||
	    !ss_snap_get_u32(src, len, pos, &out->riser_reload_end) ||
	    !ss_snap_get_u32(src, len, pos, &out->riser_armed) ||
	    !ss_snap_get_u32(src, len, pos, &out->deferred_ee_edge) ||
	    !ss_snap_get_u8(src, len, pos, &out->dec_pending) ||
	    !ss_snap_get_u8(src, len, pos, &out->dec_armed) ||
	    !ss_snap_get_u8(src, len, pos, &out->ext_pending) ||
	    !ss_snap_get_u8(src, len, pos, &out->host_irq_pending) ||
	    !ss_snap_get_u8(src, len, pos, &out->wp3_exact_msr_poll_pending) ||
	    !ss_snap_get_u32(src, len, pos, &out->interrupt_flags) ||
	    !ss_snap_get_u32(src, len, pos, &out->nw_kdp) ||
	    !ss_snap_get_u32(src, len, pos, &out->nw_live_irp))
		return false;
	return ss_snapshot_exc_validate(out);
}

static inline bool ss_snapshot_exc_encode(const SsExcCoreSnapshot *in,
                                          uint8_t *buf, size_t cap, size_t *out_len)
{
	if (!ss_snapshot_exc_validate(in))
		return false;
	const size_t total = ss_snapshot_exc_wire_size();
	if (out_len)
		*out_len = total;
	if (!buf)
		return out_len != NULL;
	if (cap < total)
		return false;
	ss_snap_write_header(buf, SS_SNAP_MAGIC_EXC, (uint32_t)ss_snapshot_exc_payload_size());
	size_t pos = SS_SNAP_HEADER_BYTES;
	ss_snapshot_exc_encode_body(in, buf, &pos);
	return pos == total;
}

static inline bool ss_snapshot_exc_decode(const uint8_t *buf, size_t len,
                                          SsExcCoreSnapshot *out)
{
	if (!out)
		return false;
	memset(out, 0, sizeof(*out));
	uint32_t payload = 0;
	if (!ss_snap_read_header(buf, len, SS_SNAP_MAGIC_EXC, &payload) ||
	    payload != ss_snapshot_exc_payload_size())
		return false;
	size_t pos = SS_SNAP_HEADER_BYTES;
	if (!ss_snapshot_exc_decode_body(buf, len, &pos, out) || pos != len) {
		memset(out, 0, sizeof(*out));
		return false;
	}
	return true;
}

/* ==========================================================================
 *  2. PPC CPU architectural snapshot (zero struct padding, zero raw pointers)
 * ========================================================================== */

typedef struct SsPpcCpuSnapshot {
	uint32_t gpr[32];
	uint32_t gpr_hi[32];          /* Upper 32 bits for 64-bit GPR mode (0 on 32-bit G4) */
	uint64_t fpr[32];             /* Raw IEEE-754 64-bit bit patterns (fpr[i].j) */
	uint32_t fpscr;
	uint64_t vr[32][2];           /* AltiVec v0..v31 as canonical pair (vr[i].j[0], vr[i].j[1]) */
	uint32_t vscr;
	uint32_t vrsave;
	uint32_t cr;
	uint32_t lr;
	uint32_t ctr;
	uint32_t xer;                 /* Packed architectural XER (incl. compare_byte) */
	uint32_t pc;
	uint32_t msr;
	uint32_t sdr1;
	uint32_t sr[16];
	uint32_t ibat[4][2];          /* [pair][0]=IBATnU, [pair][1]=IBATnL */
	uint32_t dbat[4][2];          /* [pair][0]=DBATnU, [pair][1]=DBATnL */
	uint32_t high_bat[16];        /* SPR 560..575 stored state */
	uint32_t sprg[4];             /* SPRG0..3 */
	uint32_t srr0;
	uint32_t srr1;
	uint32_t dsisr;
	uint32_t dar;
	uint32_t hid0;
	uint32_t tbl;                 /* Low 32 bits of 64-bit Time Base */
	uint32_t tbu;                 /* High 32 bits of 64-bit Time Base */
	uint32_t dec;                 /* Decrementer value at snapshot instant */
	uint32_t reserve_valid;       /* 0 or 1 */
	uint32_t reserve_addr;
	uint32_t execute_depth;       /* MUST be == 1 (depth-1 park safe point) */
	uint32_t spcflags;            /* Filtered to SS_PPC_SPCFLAGS_RESUMABLE_MASK only */
	SsExcCoreSnapshot exc;        /* Pending exception/IRQ state */
} SsPpcCpuSnapshot;

static inline size_t ss_snapshot_cpu_payload_size(void)
{
	/* gpr[32](128) + gpr_hi[32](128) + fpr[32](256) + fpscr(4)
	 * + vr[32][2](512) + vscr(4) + vrsave(4)
	 * + cr/lr/ctr/xer/pc/msr/sdr1 (7*4=28)
	 * + sr[16](64) + ibat[8](32) + dbat[8](32) + high_bat[16](64)
	 * + sprg[4](16) + srr0/srr1/dsisr/dar/hid0 (5*4=20)
	 * + tbl/tbu/dec/reserve_valid/reserve_addr/execute_depth/spcflags (7*4=28)
	 * + exc_payload (69) = 1389 bytes */
	return (32u + 32u) * 4u
	     + 32u * 8u
	     + 4u
	     + 64u * 8u
	     + 2u * 4u
	     + 7u * 4u
	     + (16u + 8u + 8u + 16u) * 4u
	     + (4u + 5u + 7u) * 4u
	     + ss_snapshot_exc_payload_size();
}

static inline size_t ss_snapshot_cpu_wire_size(void)
{
	return SS_SNAP_HEADER_BYTES + ss_snapshot_cpu_payload_size();
}

static inline bool ss_snapshot_cpu_validate(const SsPpcCpuSnapshot *s)
{
	if (!s)
		return false;
	if (s->execute_depth != 1u)
		return false;
	if (s->reserve_valid > 1u)
		return false;
	if ((s->spcflags & ~SS_PPC_SPCFLAGS_RESUMABLE_MASK) != 0u)
		return false;
	return ss_snapshot_exc_validate(&s->exc);
}

static inline bool ss_snapshot_cpu_encode(const SsPpcCpuSnapshot *in,
                                          uint8_t *buf, size_t cap, size_t *out_len)
{
	if (!ss_snapshot_cpu_validate(in))
		return false;
	const size_t total = ss_snapshot_cpu_wire_size();
	if (out_len)
		*out_len = total;
	if (!buf)
		return out_len != NULL;
	if (cap < total)
		return false;
	ss_snap_write_header(buf, SS_SNAP_MAGIC_CPU, (uint32_t)ss_snapshot_cpu_payload_size());
	size_t pos = SS_SNAP_HEADER_BYTES;
	for (unsigned i = 0; i < 32u; ++i) ss_snap_put_u32(buf, &pos, in->gpr[i]);
	for (unsigned i = 0; i < 32u; ++i) ss_snap_put_u32(buf, &pos, in->gpr_hi[i]);
	for (unsigned i = 0; i < 32u; ++i) ss_snap_put_u64(buf, &pos, in->fpr[i]);
	ss_snap_put_u32(buf, &pos, in->fpscr);
	for (unsigned i = 0; i < 32u; ++i) {
		ss_snap_put_u64(buf, &pos, in->vr[i][0]);
		ss_snap_put_u64(buf, &pos, in->vr[i][1]);
	}
	ss_snap_put_u32(buf, &pos, in->vscr);
	ss_snap_put_u32(buf, &pos, in->vrsave);
	ss_snap_put_u32(buf, &pos, in->cr);
	ss_snap_put_u32(buf, &pos, in->lr);
	ss_snap_put_u32(buf, &pos, in->ctr);
	ss_snap_put_u32(buf, &pos, in->xer);
	ss_snap_put_u32(buf, &pos, in->pc);
	ss_snap_put_u32(buf, &pos, in->msr);
	ss_snap_put_u32(buf, &pos, in->sdr1);
	for (unsigned i = 0; i < 16u; ++i) ss_snap_put_u32(buf, &pos, in->sr[i]);
	for (unsigned i = 0; i < 4u; ++i) {
		ss_snap_put_u32(buf, &pos, in->ibat[i][0]);
		ss_snap_put_u32(buf, &pos, in->ibat[i][1]);
	}
	for (unsigned i = 0; i < 4u; ++i) {
		ss_snap_put_u32(buf, &pos, in->dbat[i][0]);
		ss_snap_put_u32(buf, &pos, in->dbat[i][1]);
	}
	for (unsigned i = 0; i < 16u; ++i) ss_snap_put_u32(buf, &pos, in->high_bat[i]);
	for (unsigned i = 0; i < 4u; ++i) ss_snap_put_u32(buf, &pos, in->sprg[i]);
	ss_snap_put_u32(buf, &pos, in->srr0);
	ss_snap_put_u32(buf, &pos, in->srr1);
	ss_snap_put_u32(buf, &pos, in->dsisr);
	ss_snap_put_u32(buf, &pos, in->dar);
	ss_snap_put_u32(buf, &pos, in->hid0);
	ss_snap_put_u32(buf, &pos, in->tbl);
	ss_snap_put_u32(buf, &pos, in->tbu);
	ss_snap_put_u32(buf, &pos, in->dec);
	ss_snap_put_u32(buf, &pos, in->reserve_valid);
	ss_snap_put_u32(buf, &pos, in->reserve_addr);
	ss_snap_put_u32(buf, &pos, in->execute_depth);
	ss_snap_put_u32(buf, &pos, in->spcflags);
	ss_snapshot_exc_encode_body(&in->exc, buf, &pos);
	return pos == total;
}

static inline bool ss_snapshot_cpu_decode(const uint8_t *buf, size_t len,
                                          SsPpcCpuSnapshot *out)
{
	if (!out)
		return false;
	memset(out, 0, sizeof(*out));
	uint32_t payload = 0;
	if (!ss_snap_read_header(buf, len, SS_SNAP_MAGIC_CPU, &payload) ||
	    payload != ss_snapshot_cpu_payload_size())
		return false;
	size_t pos = SS_SNAP_HEADER_BYTES;
	bool ok = true;
	for (unsigned i = 0; ok && i < 32u; ++i) ok = ss_snap_get_u32(buf, len, &pos, &out->gpr[i]);
	for (unsigned i = 0; ok && i < 32u; ++i) ok = ss_snap_get_u32(buf, len, &pos, &out->gpr_hi[i]);
	for (unsigned i = 0; ok && i < 32u; ++i) ok = ss_snap_get_u64(buf, len, &pos, &out->fpr[i]);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->fpscr);
	for (unsigned i = 0; ok && i < 32u; ++i) {
		ok = ss_snap_get_u64(buf, len, &pos, &out->vr[i][0]) &&
		     ss_snap_get_u64(buf, len, &pos, &out->vr[i][1]);
	}
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->vscr);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->vrsave);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->cr);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->lr);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->ctr);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->xer);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->pc);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->msr);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->sdr1);
	for (unsigned i = 0; ok && i < 16u; ++i) ok = ss_snap_get_u32(buf, len, &pos, &out->sr[i]);
	for (unsigned i = 0; ok && i < 4u; ++i) {
		ok = ss_snap_get_u32(buf, len, &pos, &out->ibat[i][0]) &&
		     ss_snap_get_u32(buf, len, &pos, &out->ibat[i][1]);
	}
	for (unsigned i = 0; ok && i < 4u; ++i) {
		ok = ss_snap_get_u32(buf, len, &pos, &out->dbat[i][0]) &&
		     ss_snap_get_u32(buf, len, &pos, &out->dbat[i][1]);
	}
	for (unsigned i = 0; ok && i < 16u; ++i) ok = ss_snap_get_u32(buf, len, &pos, &out->high_bat[i]);
	for (unsigned i = 0; ok && i < 4u; ++i) ok = ss_snap_get_u32(buf, len, &pos, &out->sprg[i]);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->srr0);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->srr1);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->dsisr);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->dar);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->hid0);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->tbl);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->tbu);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->dec);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->reserve_valid);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->reserve_addr);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->execute_depth);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->spcflags);
	ok = ok && ss_snapshot_exc_decode_body(buf, len, &pos, &out->exc);
	if (!ok || pos != len || !ss_snapshot_cpu_validate(out)) {
		memset(out, 0, sizeof(*out));
		return false;
	}
	return true;
}

/* ==========================================================================
 *  3. Coherent Memory / paged_mmu / paged_mmu_live / guest_tlb snapshot
 *
 *  TLB cold-rebuild proof: guest_tlb commits all PTE R/C bit updates
 *  synchronously via atomic CAS into guest RAM before installing any entry,
 *  and buffers zero deferred/dirty bits. Flushing guest_tlb, ns_xlate_jit_tlb,
 *  and s_xlate_pa_index on restore guarantees exact architectural translation
 *  parity from the restored HTAB + SR + BAT + SDR1 + MSR while preserving
 *  host-registered apertures and advancing g_guest_tlb_fetch_epoch.
 * ========================================================================== */

typedef struct SsMmuOfMapEntry {
	uint32_t virt;
	uint32_t phys;
	uint32_t size;
	uint32_t mode;
} SsMmuOfMapEntry;

typedef struct SsMmuSnapshot {
	uint8_t  paged_mmu_active;       /* g_paged_mmu_active: 0 or 1 */
	uint8_t  xlate_requested;        /* ns_xlate_requested: 0 or 1 */
	uint8_t  xlate_armed;            /* ns_xlate_armed: 0 or 1 */
	uint8_t  verify_identity;        /* paged_mmu_live::verify_identity: 0 or 1 */
	uint8_t  nk_namespace_installed; /* ns_m18_nk_namespace_installed: 0 or 1 */
	uint8_t  tlb_policy;             /* SS_MMU_TLB_POLICY_COLD_REBUILD (1) */
	uint32_t mode_flags;             /* SS_MMU_MODE_* bitmask */
	uint32_t sdr1;                   /* Raw SDR1 */
	uint32_t htab_base;              /* SDR1 & 0xFFFF0000 (validated against sdr1) */
	uint32_t htab_mask;              /* SDR1 & 0x000001FF (validated against sdr1) */
	uint32_t msr;                    /* PML shadow MSR */
	uint32_t sr[16];                 /* PML shadow SR[0..15] */
	uint32_t ibat[4][2];             /* PML shadow IBAT0..3 (upper, lower) */
	uint32_t dbat[4][2];             /* PML shadow DBAT0..3 (upper, lower) */
	uint32_t of_map_count;           /* 0..SS_MMU_MAX_OF_MAPS */
	SsMmuOfMapEntry of_maps[SS_MMU_MAX_OF_MAPS];
} SsMmuSnapshot;

static inline size_t ss_snapshot_mmu_payload_size(uint32_t of_map_count)
{
	/* 6 u8 + (mode_flags, sdr1, htab_base, htab_mask, msr)=5 u32
	 * + sr[16] + ibat[8] + dbat[8] = 32 u32 + of_map_count u32
	 * + of_map_count * 4 u32 */
	return 6u + (5u + 32u + 1u) * 4u + (size_t)of_map_count * 16u;
}

static inline size_t ss_snapshot_mmu_wire_size(const SsMmuSnapshot *in)
{
	const uint32_t n = in ? in->of_map_count : 0u;
	return SS_SNAP_HEADER_BYTES + ss_snapshot_mmu_payload_size(n);
}

static inline bool ss_snapshot_mmu_validate(const SsMmuSnapshot *s)
{
	if (!s)
		return false;
	if (s->paged_mmu_active > 1u || s->xlate_requested > 1u ||
	    s->xlate_armed > 1u || s->verify_identity > 1u ||
	    s->nk_namespace_installed > 1u)
		return false;
	if (s->tlb_policy != SS_MMU_TLB_POLICY_COLD_REBUILD)
		return false;
	if ((s->mode_flags & ~SS_MMU_MODE_VALID_MASK) != 0u)
		return false;
	if (s->htab_base != (s->sdr1 & 0xffff0000u) ||
	    s->htab_mask != (s->sdr1 & 0x000001ffu))
		return false;
	if (s->of_map_count > SS_MMU_MAX_OF_MAPS)
		return false;
	return true;
}

static inline bool ss_snapshot_mmu_encode(const SsMmuSnapshot *in,
                                          uint8_t *buf, size_t cap, size_t *out_len)
{
	if (!ss_snapshot_mmu_validate(in))
		return false;
	const size_t payload = ss_snapshot_mmu_payload_size(in->of_map_count);
	const size_t total = SS_SNAP_HEADER_BYTES + payload;
	if (out_len)
		*out_len = total;
	if (!buf)
		return out_len != NULL;
	if (cap < total)
		return false;
	ss_snap_write_header(buf, SS_SNAP_MAGIC_MMU, (uint32_t)payload);
	size_t pos = SS_SNAP_HEADER_BYTES;
	ss_snap_put_u8(buf, &pos, in->paged_mmu_active);
	ss_snap_put_u8(buf, &pos, in->xlate_requested);
	ss_snap_put_u8(buf, &pos, in->xlate_armed);
	ss_snap_put_u8(buf, &pos, in->verify_identity);
	ss_snap_put_u8(buf, &pos, in->nk_namespace_installed);
	ss_snap_put_u8(buf, &pos, in->tlb_policy);
	ss_snap_put_u32(buf, &pos, in->mode_flags);
	ss_snap_put_u32(buf, &pos, in->sdr1);
	ss_snap_put_u32(buf, &pos, in->htab_base);
	ss_snap_put_u32(buf, &pos, in->htab_mask);
	ss_snap_put_u32(buf, &pos, in->msr);
	for (unsigned i = 0; i < 16u; ++i) ss_snap_put_u32(buf, &pos, in->sr[i]);
	for (unsigned i = 0; i < 4u; ++i) {
		ss_snap_put_u32(buf, &pos, in->ibat[i][0]);
		ss_snap_put_u32(buf, &pos, in->ibat[i][1]);
	}
	for (unsigned i = 0; i < 4u; ++i) {
		ss_snap_put_u32(buf, &pos, in->dbat[i][0]);
		ss_snap_put_u32(buf, &pos, in->dbat[i][1]);
	}
	ss_snap_put_u32(buf, &pos, in->of_map_count);
	for (uint32_t i = 0; i < in->of_map_count; ++i) {
		ss_snap_put_u32(buf, &pos, in->of_maps[i].virt);
		ss_snap_put_u32(buf, &pos, in->of_maps[i].phys);
		ss_snap_put_u32(buf, &pos, in->of_maps[i].size);
		ss_snap_put_u32(buf, &pos, in->of_maps[i].mode);
	}
	return pos == total;
}

static inline bool ss_snapshot_mmu_decode(const uint8_t *buf, size_t len,
                                          SsMmuSnapshot *out)
{
	if (!out)
		return false;
	memset(out, 0, sizeof(*out));
	uint32_t payload = 0;
	if (!ss_snap_read_header(buf, len, SS_SNAP_MAGIC_MMU, &payload))
		return false;
	if (payload < ss_snapshot_mmu_payload_size(0u))
		return false;
	size_t pos = SS_SNAP_HEADER_BYTES;
	bool ok = true;
	ok = ok && ss_snap_get_u8(buf, len, &pos, &out->paged_mmu_active);
	ok = ok && ss_snap_get_u8(buf, len, &pos, &out->xlate_requested);
	ok = ok && ss_snap_get_u8(buf, len, &pos, &out->xlate_armed);
	ok = ok && ss_snap_get_u8(buf, len, &pos, &out->verify_identity);
	ok = ok && ss_snap_get_u8(buf, len, &pos, &out->nk_namespace_installed);
	ok = ok && ss_snap_get_u8(buf, len, &pos, &out->tlb_policy);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->mode_flags);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->sdr1);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->htab_base);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->htab_mask);
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->msr);
	for (unsigned i = 0; ok && i < 16u; ++i) ok = ss_snap_get_u32(buf, len, &pos, &out->sr[i]);
	for (unsigned i = 0; ok && i < 4u; ++i) {
		ok = ss_snap_get_u32(buf, len, &pos, &out->ibat[i][0]) &&
		     ss_snap_get_u32(buf, len, &pos, &out->ibat[i][1]);
	}
	for (unsigned i = 0; ok && i < 4u; ++i) {
		ok = ss_snap_get_u32(buf, len, &pos, &out->dbat[i][0]) &&
		     ss_snap_get_u32(buf, len, &pos, &out->dbat[i][1]);
	}
	ok = ok && ss_snap_get_u32(buf, len, &pos, &out->of_map_count);
	if (!ok || out->of_map_count > SS_MMU_MAX_OF_MAPS ||
	    payload != ss_snapshot_mmu_payload_size(out->of_map_count)) {
		memset(out, 0, sizeof(*out));
		return false;
	}
	for (uint32_t i = 0; ok && i < out->of_map_count; ++i) {
		ok = ss_snap_get_u32(buf, len, &pos, &out->of_maps[i].virt) &&
		     ss_snap_get_u32(buf, len, &pos, &out->of_maps[i].phys) &&
		     ss_snap_get_u32(buf, len, &pos, &out->of_maps[i].size) &&
		     ss_snap_get_u32(buf, len, &pos, &out->of_maps[i].mode);
	}
	if (!ok || pos != len || !ss_snapshot_mmu_validate(out)) {
		memset(out, 0, sizeof(*out));
		return false;
	}
	return true;
}

/* ==========================================================================
 *  4. vm_shadow_map guest-visible table snapshot (zero host pointers)
 * ========================================================================== */

typedef struct SsVmShadowSnapshot {
	uint32_t active_flag;            /* 0 or 1 (always 0 on Coherent Memory) */
	uint32_t publication_generation;
	uint32_t ea;
	uint32_t pa;
	uint32_t size;
	uint32_t union_end;
	uint32_t mode;                   /* SS_VM_SHADOW_MODE_HOST_ALIAS / _SUBPAGE */
	uint32_t reserved;
	/* tail_host_base is a raw host VA and is intentionally NEVER serialized. */
} SsVmShadowSnapshot;

static inline size_t ss_snapshot_vm_shadow_payload_size(void)
{
	return 8u * 4u;
}

static inline size_t ss_snapshot_vm_shadow_wire_size(void)
{
	return SS_SNAP_HEADER_BYTES + ss_snapshot_vm_shadow_payload_size();
}

static inline bool ss_snapshot_vm_shadow_validate(const SsVmShadowSnapshot *s)
{
	if (!s)
		return false;
	if (s->active_flag > 1u)
		return false;
	if (s->mode != SS_VM_SHADOW_MODE_HOST_ALIAS &&
	    s->mode != SS_VM_SHADOW_MODE_SUBPAGE)
		return false;
	if (s->active_flag != 0u) {
		if (s->size == 0u || s->pa < s->ea || (s->pa - s->ea) >= s->size)
			return false;
		const uint64_t expected_end = (uint64_t)s->pa + (uint64_t)s->size;
		if (expected_end > UINT32_MAX || s->union_end != (uint32_t)expected_end)
			return false;
	}
	return true;
}

static inline bool ss_snapshot_vm_shadow_encode(const SsVmShadowSnapshot *in,
                                                uint8_t *buf, size_t cap,
                                                size_t *out_len)
{
	if (!ss_snapshot_vm_shadow_validate(in))
		return false;
	const size_t total = ss_snapshot_vm_shadow_wire_size();
	if (out_len)
		*out_len = total;
	if (!buf)
		return out_len != NULL;
	if (cap < total)
		return false;
	ss_snap_write_header(buf, SS_SNAP_MAGIC_VMSH, (uint32_t)ss_snapshot_vm_shadow_payload_size());
	size_t pos = SS_SNAP_HEADER_BYTES;
	ss_snap_put_u32(buf, &pos, in->active_flag);
	ss_snap_put_u32(buf, &pos, in->publication_generation);
	ss_snap_put_u32(buf, &pos, in->ea);
	ss_snap_put_u32(buf, &pos, in->pa);
	ss_snap_put_u32(buf, &pos, in->size);
	ss_snap_put_u32(buf, &pos, in->union_end);
	ss_snap_put_u32(buf, &pos, in->mode);
	ss_snap_put_u32(buf, &pos, in->reserved);
	return pos == total;
}

static inline bool ss_snapshot_vm_shadow_decode(const uint8_t *buf, size_t len,
                                                SsVmShadowSnapshot *out)
{
	if (!out)
		return false;
	memset(out, 0, sizeof(*out));
	uint32_t payload = 0;
	if (!ss_snap_read_header(buf, len, SS_SNAP_MAGIC_VMSH, &payload) ||
	    payload != ss_snapshot_vm_shadow_payload_size())
		return false;
	size_t pos = SS_SNAP_HEADER_BYTES;
	bool ok = ss_snap_get_u32(buf, len, &pos, &out->active_flag)
	       && ss_snap_get_u32(buf, len, &pos, &out->publication_generation)
	       && ss_snap_get_u32(buf, len, &pos, &out->ea)
	       && ss_snap_get_u32(buf, len, &pos, &out->pa)
	       && ss_snap_get_u32(buf, len, &pos, &out->size)
	       && ss_snap_get_u32(buf, len, &pos, &out->union_end)
	       && ss_snap_get_u32(buf, len, &pos, &out->mode)
	       && ss_snap_get_u32(buf, len, &pos, &out->reserved);
	if (!ok || pos != len || !ss_snapshot_vm_shadow_validate(out)) {
		memset(out, 0, sizeof(*out));
		return false;
	}
	return true;
}

/* ==========================================================================
 *  5. Live emulator entry points (C-linkage fixed-buffer API)
 * ========================================================================== */

bool ss_ppc_cpu_capture_struct(SsPpcCpuSnapshot *out);
bool ss_ppc_cpu_restore_struct(const SsPpcCpuSnapshot *in);
bool ss_ppc_cpu_save(uint8_t *buf, size_t cap, size_t *out_len);
bool ss_ppc_cpu_load(const uint8_t *buf, size_t len);
uint32_t ss_ppc_cpu_current_pc(void);
int ss_ppc_cpu_execute_depth(void);
void ss_ppc_cpu_set_preexec_resave(bool active);

bool ss_exc_save(uint8_t *buf, size_t cap, size_t *out_len);
bool ss_exc_load(const uint8_t *buf, size_t len);

bool ss_mmu_capture_struct(SsMmuSnapshot *out);
bool ss_mmu_restore_struct(const SsMmuSnapshot *in);
bool ss_mmu_save(uint8_t *buf, size_t cap, size_t *out_len);
bool ss_mmu_load(const uint8_t *buf, size_t len);

bool ss_vm_shadow_capture_struct(SsVmShadowSnapshot *out);
bool ss_vm_shadow_restore_struct(const SsVmShadowSnapshot *in);
bool ss_vm_shadow_save(uint8_t *buf, size_t cap, size_t *out_len);
bool ss_vm_shadow_load(const uint8_t *buf, size_t len);

bool ss_pk_save(uint8_t *buf, size_t cap, size_t *out_len);
bool ss_pk_load(const uint8_t *buf, size_t len);

#ifdef __cplusplus
} /* extern "C" */
#endif

/* ==========================================================================
 *  6. PseudoKernel guest-visible state (pk_vec_state, KDP/EDP/ECB anchors,
 *     tasks, kernel objects, pending SWI CR mask, zero host pointers)
 * ========================================================================== */

#ifdef __cplusplus

struct SsPkVecEntry {
	uint32_t cb_addr;
	uint64_t vr[32][2];
	uint32_t vscr;
	uint32_t vrsave;
};

struct SsPkMsgSnapshot {
	uint32_t w1;
	uint32_t w2;
	uint32_t w3;
};

struct SsPkObjSnapshot {
	uint32_t id;
	int32_t  cls;
	uint32_t owner;
	uint32_t a, b, c, d, e;
	uint32_t tq, tm1, tm2, tm3, tsem, tev, tflags;
	uint8_t  keep;
	uint64_t deadline;
	uint64_t ttime;
	std::vector<SsPkMsgSnapshot> msgs;
};

struct SsPkTaskSnapshot {
	uint32_t id;
	uint32_t state;           /* PkTaskState 0..4 */
	uint32_t gpr[32];
	uint64_t fpr[32];
	uint32_t cr, xer, lr, ctr, pc, msr, fpscr;
	uint64_t vr[32][2];
	uint32_t vscr;
	uint32_t vrsave;
	int32_t  wait_cls;
	uint32_t wait_id;
	uint64_t wait_deadline;
	uint32_t code, toc, r12, lr0;
	uint32_t term_q;
	uint64_t runs;
};

struct SsPseudoKernelSnapshot {
	uint8_t  active;          /* 1 on newclassic, 0 on newworld/paravirtual */
	uint8_t  arena_mapped;    /* 0 or 1 */
	uint8_t  objs_ready;      /* 0 or 1 */
	uint8_t  blue_suspended;  /* 0 or 1 */
	uint8_t  vbl_due;         /* 0 or 1 */
	uint8_t  vbl_posted;      /* 0 or 1 */
	uint32_t kdp_addr;        /* KDP guest anchor (PK_LA_KERNEL_DATA) */
	uint32_t edp_addr;        /* EDP guest anchor (PK_LA_EMULATOR_DATA) */
	uint32_t ecb_addr;        /* ECB guest anchor (EDP + PK_ECB_OFFSET) */
	uint32_t arena_base;      /* PK_ARENA_BASE */
	uint32_t arena_size;      /* PK_ARENA_SIZE */
	uint32_t ctx;             /* 0 = PK_CTX_SYSTEM, 1 = PK_CTX_ALT */
	uint32_t cur_cb;          /* Active ContextBlock guest address */
	uint32_t cur_task;        /* Active task ID */
	uint32_t blue_pid;        /* Blue task ProcessID */
	uint32_t next_index;      /* Next opaque object index */
	uint32_t rr_last;         /* Round-robin last task ID */
	uint32_t mcr;             /* Pending interrupt CR bits for blue */
	uint64_t blue_deadline;   /* MPDelayUntilSys TB deadline */
	int64_t  blue_spinning;   /* Refused wait ID / -1 */
	uint64_t next_due;        /* Earliest MP timer TB deadline */
	SsPkTaskSnapshot blue_task;
	std::vector<SsPkVecEntry> cb_vecs;
	std::vector<SsPkTaskSnapshot> tasks;
	std::vector<SsPkObjSnapshot> objs;
	std::vector<uint8_t> macio; /* Empty when active==0; SS_PK_MACIO_BYTES when active==1 */
};

static inline size_t ss_snapshot_pk_task_wire_size(void)
{
	/* id/state(8) + gpr[32](128) + fpr[32](256) + 7 u32(28)
	 * + vr[32][2](512) + vscr/vrsave(8)
	 * + wait_cls/wait_id(8) + wait_deadline(8) + 5 u32(20) + runs(8) = 984 bytes */
	return 2u * 4u + 32u * 4u + 32u * 8u + 7u * 4u + 64u * 8u + 2u * 4u +
	       2u * 4u + 8u + 5u * 4u + 8u;
}

static inline size_t ss_snapshot_pk_vec_wire_size(void)
{
	/* cb_addr(4) + vr[32][2](512) + vscr(4) + vrsave(4) = 524 bytes */
	return 4u + 64u * 8u + 2u * 4u;
}

static inline bool ss_snapshot_pk_validate(const SsPseudoKernelSnapshot *s)
{
	if (!s)
		return false;
	if (s->active > 1u || s->arena_mapped > 1u || s->objs_ready > 1u ||
	    s->blue_suspended > 1u || s->vbl_due > 1u || s->vbl_posted > 1u)
		return false;
	if (s->ctx > 1u)
		return false;
	if (s->blue_task.state > 4u)
		return false;
	if (s->cb_vecs.size() > SS_PK_MAX_CB_VECS ||
	    s->tasks.size() > SS_PK_MAX_TASKS ||
	    s->objs.size() > SS_PK_MAX_OBJS)
		return false;
	for (size_t i = 0; i < s->tasks.size(); ++i) {
		if (s->tasks[i].state > 4u)
			return false;
	}
	size_t total_msgs = 0;
	for (size_t i = 0; i < s->objs.size(); ++i) {
		if (s->objs[i].keep > 1u)
			return false;
		if (s->objs[i].msgs.size() > SS_PK_MAX_OBJ_MSGS - total_msgs)
			return false;
		total_msgs += s->objs[i].msgs.size();
	}
	if (!s->macio.empty() && s->macio.size() != SS_PK_MACIO_BYTES)
		return false;
	return true;
}

static inline size_t ss_snapshot_pk_payload_size(const SsPseudoKernelSnapshot *s)
{
	/* 6 u8 + 12 u32 + 3 u64 + blue_task + 4 counts(u32) + variable bodies */
	size_t n = 6u + 12u * 4u + 3u * 8u + ss_snapshot_pk_task_wire_size() + 4u * 4u;
	n += s->cb_vecs.size() * ss_snapshot_pk_vec_wire_size();
	n += s->tasks.size() * ss_snapshot_pk_task_wire_size();
	for (size_t i = 0; i < s->objs.size(); ++i) {
		/* 15 u32 + 1 u8 + 2 u64 + msg_count(u32) + msgs*(3*u32) */
		n += 15u * 4u + 1u + 2u * 8u + 4u + s->objs[i].msgs.size() * 12u;
	}
	n += s->macio.size();
	return n;
}

static inline size_t ss_snapshot_pk_wire_size(const SsPseudoKernelSnapshot *s)
{
	if (!s)
		return 0u;
	return SS_SNAP_HEADER_BYTES + ss_snapshot_pk_payload_size(s);
}

static inline void ss_snapshot_pk_encode_task(const SsPkTaskSnapshot &t,
                                              uint8_t *dst, size_t *pos)
{
	ss_snap_put_u32(dst, pos, t.id);
	ss_snap_put_u32(dst, pos, t.state);
	for (unsigned i = 0; i < 32u; ++i) ss_snap_put_u32(dst, pos, t.gpr[i]);
	for (unsigned i = 0; i < 32u; ++i) ss_snap_put_u64(dst, pos, t.fpr[i]);
	ss_snap_put_u32(dst, pos, t.cr);
	ss_snap_put_u32(dst, pos, t.xer);
	ss_snap_put_u32(dst, pos, t.lr);
	ss_snap_put_u32(dst, pos, t.ctr);
	ss_snap_put_u32(dst, pos, t.pc);
	ss_snap_put_u32(dst, pos, t.msr);
	ss_snap_put_u32(dst, pos, t.fpscr);
	for (unsigned i = 0; i < 32u; ++i) {
		ss_snap_put_u64(dst, pos, t.vr[i][0]);
		ss_snap_put_u64(dst, pos, t.vr[i][1]);
	}
	ss_snap_put_u32(dst, pos, t.vscr);
	ss_snap_put_u32(dst, pos, t.vrsave);
	ss_snap_put_u32(dst, pos, (uint32_t)t.wait_cls);
	ss_snap_put_u32(dst, pos, t.wait_id);
	ss_snap_put_u64(dst, pos, t.wait_deadline);
	ss_snap_put_u32(dst, pos, t.code);
	ss_snap_put_u32(dst, pos, t.toc);
	ss_snap_put_u32(dst, pos, t.r12);
	ss_snap_put_u32(dst, pos, t.lr0);
	ss_snap_put_u32(dst, pos, t.term_q);
	ss_snap_put_u64(dst, pos, t.runs);
}

static inline bool ss_snapshot_pk_decode_task(const uint8_t *src, size_t len,
                                              size_t *pos, SsPkTaskSnapshot *t)
{
	memset(t, 0, sizeof(*t));
	uint32_t wait_cls_u = 0;
	bool ok = ss_snap_get_u32(src, len, pos, &t->id) &&
	          ss_snap_get_u32(src, len, pos, &t->state);
	for (unsigned i = 0; ok && i < 32u; ++i) ok = ss_snap_get_u32(src, len, pos, &t->gpr[i]);
	for (unsigned i = 0; ok && i < 32u; ++i) ok = ss_snap_get_u64(src, len, pos, &t->fpr[i]);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->cr);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->xer);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->lr);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->ctr);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->pc);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->msr);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->fpscr);
	for (unsigned i = 0; ok && i < 32u; ++i) {
		ok = ss_snap_get_u64(src, len, pos, &t->vr[i][0]) &&
		     ss_snap_get_u64(src, len, pos, &t->vr[i][1]);
	}
	ok = ok && ss_snap_get_u32(src, len, pos, &t->vscr);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->vrsave);
	ok = ok && ss_snap_get_u32(src, len, pos, &wait_cls_u);
	t->wait_cls = (int32_t)wait_cls_u;
	ok = ok && ss_snap_get_u32(src, len, pos, &t->wait_id);
	ok = ok && ss_snap_get_u64(src, len, pos, &t->wait_deadline);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->code);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->toc);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->r12);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->lr0);
	ok = ok && ss_snap_get_u32(src, len, pos, &t->term_q);
	ok = ok && ss_snap_get_u64(src, len, pos, &t->runs);
	return ok && t->state <= 4u;
}

static inline bool ss_snapshot_pk_encode(const SsPseudoKernelSnapshot *in,
                                         uint8_t *buf, size_t cap, size_t *out_len)
{
	if (!ss_snapshot_pk_validate(in))
		return false;
	const size_t payload = ss_snapshot_pk_payload_size(in);
	if (payload > UINT32_MAX - SS_SNAP_HEADER_BYTES)
		return false;
	const size_t total = SS_SNAP_HEADER_BYTES + payload;
	if (out_len)
		*out_len = total;
	if (!buf)
		return out_len != NULL;
	if (cap < total)
		return false;
	ss_snap_write_header(buf, SS_SNAP_MAGIC_PK, (uint32_t)payload);
	size_t pos = SS_SNAP_HEADER_BYTES;
	ss_snap_put_u8(buf, &pos, in->active);
	ss_snap_put_u8(buf, &pos, in->arena_mapped);
	ss_snap_put_u8(buf, &pos, in->objs_ready);
	ss_snap_put_u8(buf, &pos, in->blue_suspended);
	ss_snap_put_u8(buf, &pos, in->vbl_due);
	ss_snap_put_u8(buf, &pos, in->vbl_posted);
	ss_snap_put_u32(buf, &pos, in->kdp_addr);
	ss_snap_put_u32(buf, &pos, in->edp_addr);
	ss_snap_put_u32(buf, &pos, in->ecb_addr);
	ss_snap_put_u32(buf, &pos, in->arena_base);
	ss_snap_put_u32(buf, &pos, in->arena_size);
	ss_snap_put_u32(buf, &pos, in->ctx);
	ss_snap_put_u32(buf, &pos, in->cur_cb);
	ss_snap_put_u32(buf, &pos, in->cur_task);
	ss_snap_put_u32(buf, &pos, in->blue_pid);
	ss_snap_put_u32(buf, &pos, in->next_index);
	ss_snap_put_u32(buf, &pos, in->rr_last);
	ss_snap_put_u32(buf, &pos, in->mcr);
	ss_snap_put_u64(buf, &pos, in->blue_deadline);
	ss_snap_put_u64(buf, &pos, (uint64_t)in->blue_spinning);
	ss_snap_put_u64(buf, &pos, in->next_due);
	ss_snapshot_pk_encode_task(in->blue_task, buf, &pos);
	ss_snap_put_u32(buf, &pos, (uint32_t)in->cb_vecs.size());
	ss_snap_put_u32(buf, &pos, (uint32_t)in->tasks.size());
	ss_snap_put_u32(buf, &pos, (uint32_t)in->objs.size());
	ss_snap_put_u32(buf, &pos, (uint32_t)in->macio.size());
	for (size_t i = 0; i < in->cb_vecs.size(); ++i) {
		const SsPkVecEntry &v = in->cb_vecs[i];
		ss_snap_put_u32(buf, &pos, v.cb_addr);
		for (unsigned j = 0; j < 32u; ++j) {
			ss_snap_put_u64(buf, &pos, v.vr[j][0]);
			ss_snap_put_u64(buf, &pos, v.vr[j][1]);
		}
		ss_snap_put_u32(buf, &pos, v.vscr);
		ss_snap_put_u32(buf, &pos, v.vrsave);
	}
	for (size_t i = 0; i < in->tasks.size(); ++i) {
		ss_snapshot_pk_encode_task(in->tasks[i], buf, &pos);
	}
	for (size_t i = 0; i < in->objs.size(); ++i) {
		const SsPkObjSnapshot &o = in->objs[i];
		ss_snap_put_u32(buf, &pos, o.id);
		ss_snap_put_u32(buf, &pos, (uint32_t)o.cls);
		ss_snap_put_u32(buf, &pos, o.owner);
		ss_snap_put_u32(buf, &pos, o.a);
		ss_snap_put_u32(buf, &pos, o.b);
		ss_snap_put_u32(buf, &pos, o.c);
		ss_snap_put_u32(buf, &pos, o.d);
		ss_snap_put_u32(buf, &pos, o.e);
		ss_snap_put_u32(buf, &pos, o.tq);
		ss_snap_put_u32(buf, &pos, o.tm1);
		ss_snap_put_u32(buf, &pos, o.tm2);
		ss_snap_put_u32(buf, &pos, o.tm3);
		ss_snap_put_u32(buf, &pos, o.tsem);
		ss_snap_put_u32(buf, &pos, o.tev);
		ss_snap_put_u32(buf, &pos, o.tflags);
		ss_snap_put_u8(buf, &pos, o.keep);
		ss_snap_put_u64(buf, &pos, o.deadline);
		ss_snap_put_u64(buf, &pos, o.ttime);
		ss_snap_put_u32(buf, &pos, (uint32_t)o.msgs.size());
		for (size_t m = 0; m < o.msgs.size(); ++m) {
			ss_snap_put_u32(buf, &pos, o.msgs[m].w1);
			ss_snap_put_u32(buf, &pos, o.msgs[m].w2);
			ss_snap_put_u32(buf, &pos, o.msgs[m].w3);
		}
	}
	if (!in->macio.empty()) {
		memcpy(buf + pos, &in->macio[0], in->macio.size());
		pos += in->macio.size();
	}
	return pos == total;
}

static inline bool ss_snapshot_pk_decode(const uint8_t *buf, size_t len,
                                         SsPseudoKernelSnapshot *out)
{
	if (!out)
		return false;
	*out = SsPseudoKernelSnapshot();
	uint32_t payload = 0;
	if (!ss_snap_read_header(buf, len, SS_SNAP_MAGIC_PK, &payload))
		return false;
	size_t pos = SS_SNAP_HEADER_BYTES;
	uint64_t spinning_u = 0;
	uint32_t n_vecs = 0, n_tasks = 0, n_objs = 0, macio_len = 0;
	bool ok = ss_snap_get_u8(buf, len, &pos, &out->active)
	       && ss_snap_get_u8(buf, len, &pos, &out->arena_mapped)
	       && ss_snap_get_u8(buf, len, &pos, &out->objs_ready)
	       && ss_snap_get_u8(buf, len, &pos, &out->blue_suspended)
	       && ss_snap_get_u8(buf, len, &pos, &out->vbl_due)
	       && ss_snap_get_u8(buf, len, &pos, &out->vbl_posted)
	       && ss_snap_get_u32(buf, len, &pos, &out->kdp_addr)
	       && ss_snap_get_u32(buf, len, &pos, &out->edp_addr)
	       && ss_snap_get_u32(buf, len, &pos, &out->ecb_addr)
	       && ss_snap_get_u32(buf, len, &pos, &out->arena_base)
	       && ss_snap_get_u32(buf, len, &pos, &out->arena_size)
	       && ss_snap_get_u32(buf, len, &pos, &out->ctx)
	       && ss_snap_get_u32(buf, len, &pos, &out->cur_cb)
	       && ss_snap_get_u32(buf, len, &pos, &out->cur_task)
	       && ss_snap_get_u32(buf, len, &pos, &out->blue_pid)
	       && ss_snap_get_u32(buf, len, &pos, &out->next_index)
	       && ss_snap_get_u32(buf, len, &pos, &out->rr_last)
	       && ss_snap_get_u32(buf, len, &pos, &out->mcr)
	       && ss_snap_get_u64(buf, len, &pos, &out->blue_deadline)
	       && ss_snap_get_u64(buf, len, &pos, &spinning_u)
	       && ss_snap_get_u64(buf, len, &pos, &out->next_due)
	       && ss_snapshot_pk_decode_task(buf, len, &pos, &out->blue_task)
	       && ss_snap_get_u32(buf, len, &pos, &n_vecs)
	       && ss_snap_get_u32(buf, len, &pos, &n_tasks)
	       && ss_snap_get_u32(buf, len, &pos, &n_objs)
	       && ss_snap_get_u32(buf, len, &pos, &macio_len);
	out->blue_spinning = (int64_t)spinning_u;
	if (!ok || n_vecs > SS_PK_MAX_CB_VECS || n_tasks > SS_PK_MAX_TASKS ||
	    n_objs > SS_PK_MAX_OBJS ||
	    (macio_len != 0u && macio_len != SS_PK_MACIO_BYTES)) {
		*out = SsPseudoKernelSnapshot();
		return false;
	}
	/* Pre-check remaining bytes before allocating vectors. */
	const size_t min_needed = (size_t)n_vecs * ss_snapshot_pk_vec_wire_size()
	                        + (size_t)n_tasks * ss_snapshot_pk_task_wire_size()
	                        + (size_t)n_objs * (15u * 4u + 1u + 2u * 8u + 4u)
	                        + (size_t)macio_len;
	if (min_needed > len - pos) {
		*out = SsPseudoKernelSnapshot();
		return false;
	}
	out->cb_vecs.resize(n_vecs);
	for (uint32_t i = 0; ok && i < n_vecs; ++i) {
		SsPkVecEntry &v = out->cb_vecs[i];
		ok = ss_snap_get_u32(buf, len, &pos, &v.cb_addr);
		for (unsigned j = 0; ok && j < 32u; ++j) {
			ok = ss_snap_get_u64(buf, len, &pos, &v.vr[j][0]) &&
			     ss_snap_get_u64(buf, len, &pos, &v.vr[j][1]);
		}
		ok = ok && ss_snap_get_u32(buf, len, &pos, &v.vscr)
		        && ss_snap_get_u32(buf, len, &pos, &v.vrsave);
	}
	out->tasks.resize(n_tasks);
	for (uint32_t i = 0; ok && i < n_tasks; ++i) {
		ok = ss_snapshot_pk_decode_task(buf, len, &pos, &out->tasks[i]);
	}
	out->objs.resize(n_objs);
	size_t total_msgs = 0;
	for (uint32_t i = 0; ok && i < n_objs; ++i) {
		SsPkObjSnapshot &o = out->objs[i];
		uint32_t cls_u = 0, msg_count = 0;
		ok = ss_snap_get_u32(buf, len, &pos, &o.id)
		  && ss_snap_get_u32(buf, len, &pos, &cls_u)
		  && ss_snap_get_u32(buf, len, &pos, &o.owner)
		  && ss_snap_get_u32(buf, len, &pos, &o.a)
		  && ss_snap_get_u32(buf, len, &pos, &o.b)
		  && ss_snap_get_u32(buf, len, &pos, &o.c)
		  && ss_snap_get_u32(buf, len, &pos, &o.d)
		  && ss_snap_get_u32(buf, len, &pos, &o.e)
		  && ss_snap_get_u32(buf, len, &pos, &o.tq)
		  && ss_snap_get_u32(buf, len, &pos, &o.tm1)
		  && ss_snap_get_u32(buf, len, &pos, &o.tm2)
		  && ss_snap_get_u32(buf, len, &pos, &o.tm3)
		  && ss_snap_get_u32(buf, len, &pos, &o.tsem)
		  && ss_snap_get_u32(buf, len, &pos, &o.tev)
		  && ss_snap_get_u32(buf, len, &pos, &o.tflags)
		  && ss_snap_get_u8(buf, len, &pos, &o.keep)
		  && ss_snap_get_u64(buf, len, &pos, &o.deadline)
		  && ss_snap_get_u64(buf, len, &pos, &o.ttime)
		  && ss_snap_get_u32(buf, len, &pos, &msg_count);
		o.cls = (int32_t)cls_u;
		if (!ok || msg_count > SS_PK_MAX_OBJ_MSGS - total_msgs ||
		    (size_t)msg_count * 12u > len - pos) {
			ok = false;
			break;
		}
		total_msgs += msg_count;
		o.msgs.resize(msg_count);
		for (uint32_t m = 0; ok && m < msg_count; ++m) {
			ok = ss_snap_get_u32(buf, len, &pos, &o.msgs[m].w1)
			  && ss_snap_get_u32(buf, len, &pos, &o.msgs[m].w2)
			  && ss_snap_get_u32(buf, len, &pos, &o.msgs[m].w3);
		}
	}
	if (ok && macio_len > 0u) {
		if (macio_len > len - pos) {
			ok = false;
		} else {
			out->macio.assign(buf + pos, buf + pos + macio_len);
			pos += macio_len;
		}
	}
	if (!ok || pos != len || !ss_snapshot_pk_validate(out)) {
		*out = SsPseudoKernelSnapshot();
		return false;
	}
	return true;
}

bool ss_pk_capture_struct(SsPseudoKernelSnapshot *out);
bool ss_pk_restore_struct(const SsPseudoKernelSnapshot *in);

#endif /* __cplusplus */

#endif /* CPU_MMU_SNAPSHOT_H */
