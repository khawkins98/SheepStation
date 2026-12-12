/*
 *  interrupt_flag_atomics.h - read-modify-write helpers behind atomic_add/and/or
 *
 *  SheepShaver (C) 1997-2008 Christian Bauer and Marc Hellwig
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 *
 *  This program is distributed in the hope that it will be useful,
 *  but WITHOUT ANY WARRANTY; without even the implied warranty of
 *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 *  GNU General Public License for more details.
 */

#ifndef NEWSHEEP_INTERRUPT_FLAG_ATOMICS_H
#define NEWSHEEP_INTERRUPT_FLAG_ATOMICS_H

#include <stdint.h>

/*
 * main_unix.cpp's atomic_add/atomic_and/atomic_or (EMULATED_PPC build) are thin wrappers
 * around these, so interrupt_flag_atomics_test.cpp can drive the shipped
 * implementation from several host threads without linking the emulator.
 *
 * Why the builtins: these used to be a plain read-modify-write inside
 * spin_lock/spin_unlock, and on macOS arm64 that lock compiled to nothing
 * (sysdeps.h had no __aarch64__ testandset). Host threads OR bits into
 * InterruptFlags while the CPU thread ANDs them out, so a stale store could
 * drop a fresh interrupt or revive a cleared one. A single atomic RMW needs no
 * lock and does not depend on any architecture's testandset.
 *
 * Why explicit seq_cst CAS loops + retry telemetry (#51):
 * Using __atomic_compare_exchange_n(..., __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)
 * preserves sequential consistency on commit while counting true CAS retries
 * under multi-thread contention. The retry counter is touched ONLY in the
 * failure path so uncontended RMWs pay zero extra shared writes.
 *
 * Why SEQ_CST, not ACQ_REL: SetInterruptFlag ORs a bit and then reads the
 * host-IRQ latch (SheepExcHostIrqAssert); ClearInterruptFlag ANDs a bit and
 * then reads InterruptFlags to decide whether to deassert. That is a
 * store-then-load-of-another-location pattern on two threads, which acq_rel
 * does not forbid. Formally the later loads are plain/volatile, not seq_cst,
 * so the C++ model does not fully order them either. On LSE targets (the
 * Apple arm64 default) seq_cst CAS compiles to CASAL, and a non-LSE armv8.0
 * build emits an LDAXR/STLXR loop. Either way the callers' re-checks close the window.
 *
 * Bound: this makes each individual RMW atomic. It does not make a caller's
 * multi-step sequence (RMW, then latch, then PIC edge, then kick) atomic;
 * ClearInterruptFlag's re-check after deassert still owns that window.
 */

struct NsInterruptFlagAtomicsStats {
	uint64_t retries_add;
	uint64_t retries_and;
	uint64_t retries_or;
};

static inline NsInterruptFlagAtomicsStats *ns_interrupt_flag_atomics_stats_ptr(void)
{
	static NsInterruptFlagAtomicsStats stats = {0, 0, 0};
	return &stats;
}

static inline NsInterruptFlagAtomicsStats ns_interrupt_flag_atomics_stats_snapshot(void)
{
	NsInterruptFlagAtomicsStats *s = ns_interrupt_flag_atomics_stats_ptr();
	NsInterruptFlagAtomicsStats out;
	out.retries_add = __atomic_load_n(&s->retries_add, __ATOMIC_RELAXED);
	out.retries_and = __atomic_load_n(&s->retries_and, __ATOMIC_RELAXED);
	out.retries_or = __atomic_load_n(&s->retries_or, __ATOMIC_RELAXED);
	return out;
}

static inline void ns_interrupt_flag_atomics_stats_reset(void)
{
	NsInterruptFlagAtomicsStats *s = ns_interrupt_flag_atomics_stats_ptr();
	__atomic_store_n(&s->retries_add, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&s->retries_and, 0, __ATOMIC_RELAXED);
	__atomic_store_n(&s->retries_or, 0, __ATOMIC_RELAXED);
}

static inline int ns_atomic_fetch_add_int(int *var, int v)
{
	int expected = __atomic_load_n(var, __ATOMIC_RELAXED);
	while (!__atomic_compare_exchange_n(var, &expected,
	                                    (int)((unsigned int)expected + (unsigned int)v),
	                                    false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
		__atomic_fetch_add(&ns_interrupt_flag_atomics_stats_ptr()->retries_add,
		                   1, __ATOMIC_RELAXED);
	}
	return expected;
}

static inline int ns_atomic_fetch_and_int(int *var, int v)
{
	int expected = __atomic_load_n(var, __ATOMIC_RELAXED);
	while (!__atomic_compare_exchange_n(var, &expected, expected & v,
	                                    false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
		__atomic_fetch_add(&ns_interrupt_flag_atomics_stats_ptr()->retries_and,
		                   1, __ATOMIC_RELAXED);
	}
	return expected;
}

static inline int ns_atomic_fetch_or_int(int *var, int v)
{
	int expected = __atomic_load_n(var, __ATOMIC_RELAXED);
	while (!__atomic_compare_exchange_n(var, &expected, expected | v,
	                                    false, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
		__atomic_fetch_add(&ns_interrupt_flag_atomics_stats_ptr()->retries_or,
		                   1, __ATOMIC_RELAXED);
	}
	return expected;
}

#endif /* NEWSHEEP_INTERRUPT_FLAG_ATOMICS_H */
