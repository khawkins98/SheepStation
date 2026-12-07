/*
 *  exc_inject.cpp - NS_M18 S3 (Operation NewSheep) T2: the host->NK EXT-injection
 *                   shim (LOAD-BEARING). See exc_inject.h for the architecture.
 *
 *  Pure module: no globals, no emulator dependencies. CONSUMES ExcEnter only —
 *  the PEM mask math in exc_core.cpp is LAW and is never referenced here beyond
 *  the public ExcEnter() call. g_exc_entry_table is DELIBERATELY NOT referenced:
 *  the injection builds its own NK-resolved table so a future T3 retirement of
 *  g_exc_entry_table cannot sever the async device-IRQ->NK-EXT seam.
 */

#include "exc_inject.h"

uint32_t ExcResolveNkCurrentExtVector(uint32_t vector_table_base,
                                     ExcGuestRead32 read32, void *ctx)
{
	if (!read32 || vector_table_base == 0u || vector_table_base == 0xDEADBEEFu ||
	    vector_table_base == 0xFFFFFFFFu)
		return 0;
	uint32_t v = read32(vector_table_base + NK_VECTOR_EXT_SLOT_OFFSET, ctx);
	/* Sentinel guard (Stop-rule #6/#9): an uninstalled / poisoned slot means the
	 * NK's KDP table has not been written yet (pre-S2b: no loader to run the
	 * install). Report UNRESOLVED — the caller STOPs rather than vector into
	 * junk. */
	if (v == 0u || v == 0xDEADBEEFu || v == 0xFFFFFFFFu)
		return 0;
	return v;
}

ExcTransition ExcInjectExternal(uint32_t restart_pc, uint32_t cur_msr,
                                uint32_t vector_table_base,
                                ExcGuestRead32 read32, void *ctx,
                                uint32_t *out_vector)
{
	uint32_t vec = ExcResolveNkCurrentExtVector(vector_table_base, read32, ctx);
	if (out_vector)
		*out_vector = vec;
	if (vec == 0u) {
		/* Unresolved: do not vector. pc = EXC_PC_UNRESOLVED signals STOP. */
		ExcTransition t;
		t.srr0 = 0u;
		t.srr1 = 0u;
		t.msr  = 0u;
		t.pc   = EXC_PC_UNRESOLVED;
		return t;
	}
	/* LOCAL table — NOT g_exc_entry_table. external_entry carries the live
	 * NK-resolved vector; the remaining fields stay 0. Because external_entry is
	 * nonzero, ExcEnter(EXC_EXTERNAL) dispatches HERE (never the interrupt_entry
	 * fallback), so this path is provably independent of g_exc_entry_table. */
	ExcEntryTable nk_tbl;
	nk_tbl.interrupt_entry = 0u;
	nk_tbl.syscall_entry   = 0u;
	nk_tbl.program_entry   = 0u;
	nk_tbl.external_entry  = vec;
	nk_tbl.data_storage_entry = 0u;
	return ExcEnter(restart_pc, cur_msr, EXC_EXTERNAL, &nk_tbl);
}

/* NS_M18 S3-impl T4: generic live-KDP vector resolver (the EXT resolver one slot
 * over) with the same Stop-rule #6 sentinel guard. */
uint32_t ExcResolveNkVector(uint32_t kdp_base, uint32_t slot_offset,
                            ExcGuestRead32 read32, void *ctx)
{
	/* A null/poisoned base is not a vector table. In particular, SPRG3 is zero
	 * early in NewWorld startup; reading slot +0x24 from that base aliases low
	 * memory and can look like a valid DEC target, causing an exception before
	 * the NK publishes its real PROGRAM vector. Match the current-EXT resolver's
	 * base guard and defer without touching guest memory. */
	if (!read32 || kdp_base == 0u || kdp_base == 0xDEADBEEFu ||
	    kdp_base == 0xFFFFFFFFu)
		return 0;
	uint32_t v = read32(kdp_base + slot_offset, ctx);
	if (v == 0u || v == 0xDEADBEEFu || v == 0xFFFFFFFFu)
		return 0;
	return v;
}

static ExcTransition exc_unresolved(void)
{
	ExcTransition t;
	t.srr0 = 0u; t.srr1 = 0u; t.msr = 0u; t.pc = EXC_PC_UNRESOLVED;
	return t;
}

ExcTransition ExcInjectSyscall(uint32_t restart_pc, uint32_t cur_msr,
                               uint32_t kdp_base, ExcGuestRead32 read32, void *ctx,
                               uint32_t *out_vector)
{
	uint32_t vec = ExcResolveNkVector(kdp_base, NK_KDP_SC_VECTOR_OFFSET, read32, ctx);
	if (out_vector)
		*out_vector = vec;
	if (vec == 0u)
		return exc_unresolved();
	/* LOCAL table — syscall_entry only; ExcEnter(EXC_SC) dispatches HERE, provably
	 * independent of g_exc_entry_table. */
	ExcEntryTable nk_tbl;
	nk_tbl.interrupt_entry = 0u;
	nk_tbl.syscall_entry   = vec;
	nk_tbl.program_entry   = 0u;
	nk_tbl.external_entry  = 0u;
	nk_tbl.data_storage_entry = 0u;
	return ExcEnter(restart_pc, cur_msr, EXC_SC, &nk_tbl);
}

ExcTransition ExcInjectProgram(uint32_t restart_pc, uint32_t cur_msr,
                               uint32_t kdp_base, ExcGuestRead32 read32, void *ctx,
                               uint32_t *out_vector)
{
	uint32_t vec = ExcResolveNkVector(kdp_base, NK_KDP_PROGRAM_VECTOR_OFFSET, read32, ctx);
	if (out_vector)
		*out_vector = vec;
	if (vec == 0u)
		return exc_unresolved();
	ExcEntryTable nk_tbl;
	nk_tbl.interrupt_entry = 0u;
	nk_tbl.syscall_entry   = 0u;
	nk_tbl.program_entry   = vec;
	nk_tbl.external_entry  = 0u;
	nk_tbl.data_storage_entry = 0u;
	return ExcEnter(restart_pc, cur_msr, EXC_PROGRAM, &nk_tbl);
}

ExcTransition ExcInjectDataStorage(uint32_t restart_pc, uint32_t cur_msr,
                                   uint32_t vector_table_base,
                                   ExcGuestRead32 read32, void *ctx,
                                   uint32_t *out_vector)
{
	uint32_t vec = ExcResolveNkVector(vector_table_base,
	                                 NK_VECTOR_DSI_SLOT_OFFSET, read32, ctx);
	if (out_vector)
		*out_vector = vec;
	if (vec == 0u)
		return exc_unresolved();
	ExcEntryTable nk_tbl = {};
	nk_tbl.data_storage_entry = vec;
	return ExcEnter(restart_pc, cur_msr, EXC_DATA_STORAGE, &nk_tbl);
}
