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
 * main_unix.cpp's extern "C" atomic_add/atomic_and/atomic_or are thin wrappers
 * around these, so interrupt_flag_atomics_test.cpp can drive the shipped
 * implementation from several host threads without linking the emulator.
 *
 * Extracted unchanged: on macOS arm64 the old spin_lock/spin_unlock compiled
 * to nothing (sysdeps.h had no __aarch64__ testandset), so the body that ran
 * was this plain read-modify-write.
 */

static inline int ns_atomic_fetch_add_int(int *var, int v)
{
	int ret = *var;
	*var += v;
	return ret;
}

static inline int ns_atomic_fetch_and_int(int *var, int v)
{
	int ret = *var;
	*var &= v;
	return ret;
}

static inline int ns_atomic_fetch_or_int(int *var, int v)
{
	int ret = *var;
	*var |= v;
	return ret;
}

#endif /* NEWSHEEP_INTERRUPT_FLAG_ATOMICS_H */
