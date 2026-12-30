/*
 *  exc_inject.h - NS_M18 S3 (Operation NewSheep) T2: the host->NK EXT-injection
 *                 shim (LOAD-BEARING).
 *
 *  Pure module (no globals, no emulator dependencies, stdint only) so the
 *  PLANTED-TABLE micro-test (test_exc_inject) can exercise the exact resolve +
 *  inject path the runtime uses.
 *
 *  Architecture (FINDINGS-s3-two-supervisor.md §★, BINDING): pure REPLACE for
 *  the synchronous NK<->host seams PLUS this permanent, bounded EXT-injection
 *  shim for the ASYNCHRONOUS seam (host device-IRQ -> NK EXT vector). Pure
 *  REPLACE would sever the only device-IRQ->CPU-EXT path when T3 retires
 *  deliver_pending_dec_exception() + g_exc_entry_table; this shim re-routes that
 *  exact async seam: poll the KEPT host-IRQ pending flag, resolve the NK's REAL
 *  EXT vector from the CURRENT vector table selected by SPRG3, inject via the
 *  KEPT ExcEnter() RE-POINTED at that vector (NOT g_exc_entry_table). PEM mask
 *  math (exc_core) is LAW and UNTOUCHED — this module only CONSUMES ExcEnter.
 */

#ifndef EXC_INJECT_H
#define EXC_INJECT_H

#include <stdint.h>
#include "exc_core.h"

/* EXT (vector 0x500) and DEC (vector 0x900) are slots 5/+0x14 and 9/+0x24 in
 * whichever 48-entry vector table SPRG3 currently selects. System/68k uses
 * KDP+0x360; native Alternate uses KDP+0x420; the power-idle service selects a
 * third table whose reset/EXT/DEC slots all return directly to the wake
 * continuation. The physical exception stubs dispatch through SPRG3, so neither
 * source may resolve unconditionally from the System KDP table. */
#define NK_VECTOR_EXT_SLOT_OFFSET  (5u * 4u)
#define NK_VECTOR_DEC_SLOT_OFFSET  (9u * 4u)
#define NK_KDP_EXT_VECTOR_OFFSET  0x374u

/* Caller-supplied checked 32-bit big-endian physical reader (returns false when
 * the address is unaligned, out-of-bounds, MMIO, or unbacked on the host,
 * distinguishing a failed read from a slot word equal to 0). ctx is forwarded
 * verbatim. */
typedef bool (*ExcCheckedRead32)(uint32_t guest_addr, uint32_t *out, void *ctx);

/* Legacy unchecked 32-bit big-endian guest reader retained for existing KDP
 * callers outside the physical SPRG3 table routes. ctx is forwarded verbatim. */
typedef uint32_t (*ExcGuestRead32)(uint32_t guest_addr, void *ctx);

/* Resolve the NK's REAL EXT vector from the current SPRG3-selected vector table.
 * Sentinels mapped to 0 (Stop-rule #6): a null/poisoned table base, an
 * overflowing base + slot offset, a failed checked read, or a slot value of
 * 0x00000000, 0xDEADBEEF, 0xFFFFFFFF. */
uint32_t ExcResolveNkCurrentExtVector(uint32_t vector_table_base,
                                     ExcCheckedRead32 read32, void *ctx);
uint32_t ExcResolveNkCurrentExtVector(uint32_t vector_table_base,
                                     ExcGuestRead32 read32, void *ctx);

/* Build the host->NK EXT-injection transition. Resolves the EXT vector from the
 * current vector table, builds a LOCAL one-field ExcEntryTable (external_entry =
 * resolved vector; g_exc_entry_table is DELIBERATELY NOT consulted — this module
 * never references it) and computes the transition via ExcEnter(EXC_EXTERNAL).
 *
 * *out_vector receives the resolved vector (0 on unresolved). On unresolved the
 * returned transition has pc == EXC_PC_UNRESOLVED (caller STOPs, does NOT
 * deliver). */
ExcTransition ExcInjectExternal(uint32_t restart_pc, uint32_t cur_msr,
                                uint32_t vector_table_base,
                                ExcCheckedRead32 read32, void *ctx,
                                uint32_t *out_vector);
ExcTransition ExcInjectExternal(uint32_t restart_pc, uint32_t cur_msr,
                                uint32_t vector_table_base,
                                ExcGuestRead32 read32, void *ctx,
                                uint32_t *out_vector);

/* NS_M18 S3-impl T4 (Operation NewSheep) — the SYNCHRONOUS sc + program seams, same
 * pattern as the EXT injector. The NK publishes its sc (vector 0xC00) handler at
 * KDP+0x390 (=0x50314ac0 in the 9.0.1 boot) and its program (vector 0x700) handler at
 * KDP+0x37c (=0x50314700); both are runtime-installed, NEVER hardcoded (Stop-rule
 * #6/#9). Under the master gate the forged g_exc_entry_table.{syscall,program}_entry
 * constants are NULLED, so execute_syscall / execute_illegal's twi-arm resolve LIVE
 * here and ExcEnter re-pointed at a LOCAL table (g_exc_entry_table never consulted).
 * A base or slot value of 0/DEADBEEF/~0 resolves to 0 =>
 * pc==EXC_PC_UNRESOLVED (install not run — pre-S2b). */
#define NK_KDP_SC_VECTOR_OFFSET       0x390u
#define NK_KDP_PROGRAM_VECTOR_OFFSET  0x37cu
#define NK_VECTOR_DSI_SLOT_OFFSET     (3u * 4u)

uint32_t ExcResolveNkVector(uint32_t kdp_base, uint32_t slot_offset,
                            ExcCheckedRead32 read32, void *ctx);
uint32_t ExcResolveNkVector(uint32_t kdp_base, uint32_t slot_offset,
                            ExcGuestRead32 read32, void *ctx);

ExcTransition ExcInjectSyscall(uint32_t restart_pc, uint32_t cur_msr,
                               uint32_t kdp_base, ExcCheckedRead32 read32, void *ctx,
                               uint32_t *out_vector);
ExcTransition ExcInjectSyscall(uint32_t restart_pc, uint32_t cur_msr,
                               uint32_t kdp_base, ExcGuestRead32 read32, void *ctx,
                               uint32_t *out_vector);

ExcTransition ExcInjectProgram(uint32_t restart_pc, uint32_t cur_msr,
                               uint32_t kdp_base, ExcCheckedRead32 read32, void *ctx,
                               uint32_t *out_vector);
ExcTransition ExcInjectProgram(uint32_t restart_pc, uint32_t cur_msr,
                               uint32_t kdp_base, ExcGuestRead32 read32, void *ctx,
                               uint32_t *out_vector);

/* Resolve the DSI handler from the current SPRG3-selected vector table and
 * compose a restartable data-storage transition. The vector table is an input:
 * System, Alternate, and MemRetry contexts may select different handlers. */
ExcTransition ExcInjectDataStorage(uint32_t restart_pc, uint32_t cur_msr,
                                   uint32_t vector_table_base,
                                   ExcCheckedRead32 read32, void *ctx,
                                   uint32_t *out_vector);
ExcTransition ExcInjectDataStorage(uint32_t restart_pc, uint32_t cur_msr,
                                   uint32_t vector_table_base,
                                   ExcGuestRead32 read32, void *ctx,
                                   uint32_t *out_vector);

#endif /* EXC_INJECT_H */
