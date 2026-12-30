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

static bool exc_sentinel(uint32_t v)
{
	return v == 0u || v == 0xDEADBEEFu || v == 0xFFFFFFFFu;
}

static bool exc_table_slot_addr(uint32_t base, uint32_t slot_offset, uint32_t *out_addr)
{
	/* A null/poisoned base is not a vector table. In particular, SPRG3 is zero
	 * early in NewWorld startup; reading slot +0x24 from that base aliases low
	 * memory and can look like a valid DEC target. Check overflow before addition
	 * so a high base + slot_offset cannot wrap into low memory. */
	if (exc_sentinel(base) || base > 0xffffffffu - slot_offset)
		return false;
	*out_addr = base + slot_offset;
	return true;
}

static ExcTransition exc_unresolved(void)
{
	ExcTransition t;
	t.srr0 = 0u;
	t.srr1 = 0u;
	t.msr  = 0u;
	t.pc   = EXC_PC_UNRESOLVED;
	return t;
}

static ExcTransition exc_build_external(uint32_t restart_pc, uint32_t cur_msr,
                                        uint32_t vec, uint32_t *out_vector)
{
	if (out_vector)
		*out_vector = vec;
	if (vec == 0u)
		return exc_unresolved();
	/* LOCAL table — NOT g_exc_entry_table. external_entry carries the live
	 * NK-resolved vector; the remaining fields stay 0. Because external_entry is
	 * nonzero, ExcEnter(EXC_EXTERNAL) dispatches HERE (never the interrupt_entry
	 * fallback), so this path is provably independent of g_exc_entry_table. */
	ExcEntryTable nk_tbl = {};
	nk_tbl.external_entry = vec;
	return ExcEnter(restart_pc, cur_msr, EXC_EXTERNAL, &nk_tbl);
}

static ExcTransition exc_build_syscall(uint32_t restart_pc, uint32_t cur_msr,
                                       uint32_t vec, uint32_t *out_vector)
{
	if (out_vector)
		*out_vector = vec;
	if (vec == 0u)
		return exc_unresolved();
	ExcEntryTable nk_tbl = {};
	nk_tbl.syscall_entry = vec;
	return ExcEnter(restart_pc, cur_msr, EXC_SC, &nk_tbl);
}

static ExcTransition exc_build_program(uint32_t restart_pc, uint32_t cur_msr,
                                       uint32_t vec, uint32_t *out_vector)
{
	if (out_vector)
		*out_vector = vec;
	if (vec == 0u)
		return exc_unresolved();
	ExcEntryTable nk_tbl = {};
	nk_tbl.program_entry = vec;
	return ExcEnter(restart_pc, cur_msr, EXC_PROGRAM, &nk_tbl);
}

static ExcTransition exc_build_data_storage(uint32_t restart_pc, uint32_t cur_msr,
                                            uint32_t vec, uint32_t *out_vector)
{
	if (out_vector)
		*out_vector = vec;
	if (vec == 0u)
		return exc_unresolved();
	ExcEntryTable nk_tbl = {};
	nk_tbl.data_storage_entry = vec;
	return ExcEnter(restart_pc, cur_msr, EXC_DATA_STORAGE, &nk_tbl);
}

uint32_t ExcResolveNkVector(uint32_t kdp_base, uint32_t slot_offset,
                            ExcCheckedRead32 read32, void *ctx)
{
	uint32_t addr = 0u;
	if (!read32 || !exc_table_slot_addr(kdp_base, slot_offset, &addr))
		return 0u;
	uint32_t v = 0u;
	if (!read32(addr, &v, ctx) || exc_sentinel(v))
		return 0u;
	return v;
}

uint32_t ExcResolveNkVector(uint32_t kdp_base, uint32_t slot_offset,
                            ExcGuestRead32 read32, void *ctx)
{
	uint32_t addr = 0u;
	if (!read32 || !exc_table_slot_addr(kdp_base, slot_offset, &addr))
		return 0u;
	uint32_t v = read32(addr, ctx);
	if (exc_sentinel(v))
		return 0u;
	return v;
}

uint32_t ExcResolveNkCurrentExtVector(uint32_t vector_table_base,
                                     ExcCheckedRead32 read32, void *ctx)
{
	return ExcResolveNkVector(vector_table_base, NK_VECTOR_EXT_SLOT_OFFSET, read32, ctx);
}

uint32_t ExcResolveNkCurrentExtVector(uint32_t vector_table_base,
                                     ExcGuestRead32 read32, void *ctx)
{
	return ExcResolveNkVector(vector_table_base, NK_VECTOR_EXT_SLOT_OFFSET, read32, ctx);
}

ExcTransition ExcInjectExternal(uint32_t restart_pc, uint32_t cur_msr,
                                uint32_t vector_table_base,
                                ExcCheckedRead32 read32, void *ctx,
                                uint32_t *out_vector)
{
	return exc_build_external(
		restart_pc, cur_msr,
		ExcResolveNkCurrentExtVector(vector_table_base, read32, ctx),
		out_vector);
}

ExcTransition ExcInjectExternal(uint32_t restart_pc, uint32_t cur_msr,
                                uint32_t vector_table_base,
                                ExcGuestRead32 read32, void *ctx,
                                uint32_t *out_vector)
{
	return exc_build_external(
		restart_pc, cur_msr,
		ExcResolveNkCurrentExtVector(vector_table_base, read32, ctx),
		out_vector);
}

ExcTransition ExcInjectSyscall(uint32_t restart_pc, uint32_t cur_msr,
                               uint32_t kdp_base, ExcCheckedRead32 read32, void *ctx,
                               uint32_t *out_vector)
{
	return exc_build_syscall(
		restart_pc, cur_msr,
		ExcResolveNkVector(kdp_base, NK_KDP_SC_VECTOR_OFFSET, read32, ctx),
		out_vector);
}

ExcTransition ExcInjectSyscall(uint32_t restart_pc, uint32_t cur_msr,
                               uint32_t kdp_base, ExcGuestRead32 read32, void *ctx,
                               uint32_t *out_vector)
{
	return exc_build_syscall(
		restart_pc, cur_msr,
		ExcResolveNkVector(kdp_base, NK_KDP_SC_VECTOR_OFFSET, read32, ctx),
		out_vector);
}

ExcTransition ExcInjectProgram(uint32_t restart_pc, uint32_t cur_msr,
                               uint32_t kdp_base, ExcCheckedRead32 read32, void *ctx,
                               uint32_t *out_vector)
{
	return exc_build_program(
		restart_pc, cur_msr,
		ExcResolveNkVector(kdp_base, NK_KDP_PROGRAM_VECTOR_OFFSET, read32, ctx),
		out_vector);
}

ExcTransition ExcInjectProgram(uint32_t restart_pc, uint32_t cur_msr,
                               uint32_t kdp_base, ExcGuestRead32 read32, void *ctx,
                               uint32_t *out_vector)
{
	return exc_build_program(
		restart_pc, cur_msr,
		ExcResolveNkVector(kdp_base, NK_KDP_PROGRAM_VECTOR_OFFSET, read32, ctx),
		out_vector);
}

ExcTransition ExcInjectDataStorage(uint32_t restart_pc, uint32_t cur_msr,
                                   uint32_t vector_table_base,
                                   ExcCheckedRead32 read32, void *ctx,
                                   uint32_t *out_vector)
{
	return exc_build_data_storage(
		restart_pc, cur_msr,
		ExcResolveNkVector(vector_table_base, NK_VECTOR_DSI_SLOT_OFFSET, read32, ctx),
		out_vector);
}

ExcTransition ExcInjectDataStorage(uint32_t restart_pc, uint32_t cur_msr,
                                   uint32_t vector_table_base,
                                   ExcGuestRead32 read32, void *ctx,
                                   uint32_t *out_vector)
{
	return exc_build_data_storage(
		restart_pc, cur_msr,
		ExcResolveNkVector(vector_table_base, NK_VECTOR_DSI_SLOT_OFFSET, read32, ctx),
		out_vector);
}
