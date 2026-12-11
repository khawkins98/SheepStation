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
 * Why SEQ_CST, not ACQ_REL: SetInterruptFlag ORs a bit and then reads the
 * host-IRQ latch (SheepExcHostIrqAssert); ClearInterruptFlag ANDs a bit and
 * then reads InterruptFlags to decide whether to deassert. That is a
 * store-then-load-of-another-location pattern on two threads, which acq_rel
 * does not forbid. Formally the later loads are plain/volatile, not seq_cst,
 * so the C++ model does not fully order them either. On LSE targets (the
 * Apple arm64 default) the RMW is one LDSETAL/LDCLRAL/LDADDAL, the same
 * instruction acq_rel would emit, so seq_cst costs nothing; a non-LSE armv8.0
 * build emits an LDAXR/STLXR loop that does not order a later plain load
 * after its store. Either way the callers' re-checks close the window.
 *
 * Bound: this makes each individual RMW atomic. It does not make a caller's
 * multi-step sequence (RMW, then latch, then PIC edge, then kick) atomic;
 * ClearInterruptFlag's re-check after deassert still owns that window.
 */

static inline int ns_atomic_fetch_add_int(int *var, int v)
{
	return __atomic_fetch_add(var, v, __ATOMIC_SEQ_CST);
}

static inline int ns_atomic_fetch_and_int(int *var, int v)
{
	return __atomic_fetch_and(var, v, __ATOMIC_SEQ_CST);
}

static inline int ns_atomic_fetch_or_int(int *var, int v)
{
	return __atomic_fetch_or(var, v, __ATOMIC_SEQ_CST);
}

#endif /* NEWSHEEP_INTERRUPT_FLAG_ATOMICS_H */
