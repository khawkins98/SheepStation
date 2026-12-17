/*
 *  spcflags.hpp - CPU special flags
 *
 *  Kheperix (C) 2003-2005 Gwenole Beauchesne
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
 *
 *  You should have received a copy of the GNU General Public License
 *  along with this program; if not, write to the Free Software
 *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 */

#ifndef SPCFLAGS_H
#define SPCFLAGS_H

#include <atomic>

/**
 *		Basic special flags
 **/

enum {
	SPCFLAG_CPU_EXEC_RETURN			= 1 << 0,	// Return from emulation loop
	SPCFLAG_CPU_TRIGGER_INTERRUPT	= 1 << 1,	// Trigger user interrupt
	SPCFLAG_CPU_HANDLE_INTERRUPT	= 1 << 2,	// Call user interrupt handler
	SPCFLAG_CPU_ENTER_MON			= 1 << 3,	// Enter cxmon
	SPCFLAG_JIT_EXEC_RETURN			= 1 << 4,	// Return from compiled code
	SPCFLAG_CPU_PROFILE_PHASE		= 1 << 5,	// Apply queued profiler phase transition
	SPCFLAG_CPU_SFX_CAPSULE			= 1 << 6,	// Apply queued SFX postmortem transition
	/* #1950 NS_VIRT_TICK=icount only: the CPU thread's own work counter crossed the next
	 * 60 Hz deadline.  Set ONLY by the CPU thread (interpreter lanes, and a JIT helper at a
	 * block body entry), never by a host thread, so the poll that consumes it sits at a
	 * guest-path-determined boundary.  Outside PPCR_SPCFLAGS_POLL_MASK: the JIT tests it
	 * with its own TBNZ, emitted only when the switch is armed, so unarmed codegen is
	 * unchanged. */
	SPCFLAG_CPU_VIRT_TICK			= 1 << 7,
	/* #1981 NS_GUEST_CLOCK=cpu only: a host thread (tick_func's paced sleep, ~1 kHz) asks the
	 * CPU thread to checkpoint the paced guest clock (credit its CPU time and publish).  The
	 * clock has one writer, the CPU thread, so the host thread can only request.  A flag is
	 * needed because chained JIT blocks return to C only for a spcflag.  Unlike bit 7 this
	 * one IS host-raised; it changes no guest state by itself.  Outside
	 * PPCR_SPCFLAGS_POLL_MASK: the JIT tests it with its own TBNZ, emitted only when the
	 * switch is armed, so unarmed codegen is unchanged. */
	SPCFLAG_CPU_CLOCK_CHECKPOINT	= 1 << 8,
	/* #1999/#2000 NS_VIRT_EVENTS=cpu only: a host thread pushed a guest-visible write into
	 * the ns_virt_events ring (SetInterruptFlag, tick_func's 0x16a/0x20c/PIC pieces), the
	 * scheduler queue changed, or the pump saw a due timer.  check_spcflags drains the ring
	 * and services the scheduler on the CPU thread.  Host-raised, like bit 8; the bit itself
	 * is only a wake -- the payload is in the ring, published with its own release/acquire.
	 * Outside PPCR_SPCFLAGS_POLL_MASK: the JIT tests it with its own TBNZ, emitted only when
	 * the switch is armed, so unarmed codegen is unchanged. */
	SPCFLAG_CPU_VIRT_EVENTS			= 1 << 9,
	// Default-off CPU-owned register/Tick observation; no guest interrupt.
	SPCFLAG_CPU_STATE_SNAPSHOT = 1 << 10,
	/* #2927 C4 stage 1: a dispatcher-consumed JIT flush latch was set from inside generated
	 * code (ns_m18_vm_shadow_jit_flush_pending, raised by the VM-shadow publish EMUL_OP, whose
	 * F-line bridge exit chains).  The bit itself does nothing: it makes the next conditional
	 * bclr/bcctr not-taken exit (which tests every bit but JIT_EXEC_RETURN) return to the
	 * dispatcher, which consumes the latch; check_spcflags clears it.  Outside
	 * PPCR_SPCFLAGS_POLL_MASK, so block-entry polls ignore it and their codegen is unchanged. */
	SPCFLAG_JIT_FLUSH_REQUEST = 1 << 11,
	/* WB-2: 4 ms duty-cycle CPU speed pacer wake. Outside PPCR_SPCFLAGS_POLL_MASK
	 * and tested by an armed-only TBNZ #12 so 100% emits zero extra JIT code and
	 * never reuses SPCFLAG_CPU_TRIGGER_INTERRUPT. */
	SPCFLAG_CPU_PACE = 1 << 12,
	/* #2975: a terminal unwind request from outside the guest's own control flow: a host quit
	 * (RequestHostForceQuit: native-wire SIGTERM, SDL quit dialog, fatal refusals, diagnostic
	 * stops) or a Cuda POWERDOWN/RESET (ns_request_cpu_exec_return).  Before #2975 these set
	 * SPCFLAG_CPU_EXEC_RETURN, which also ends a NESTED execute(): a request that landed while
	 * an EmulOp ran a nested routine cut that routine short (half-finished registers, r1 off by
	 * its frame) and the outer level then ran on with the request consumed and lost.
	 * check_spcflags honours this bit only at execute depth 1; deeper, it parks the request and
	 * execute() re-raises it when depth returns to 1 (ppc-cpu.cpp).  Bit 31 so that the block-
	 * entry poll mask {0..3, 31} is still one A64 logical immediate (a rotated run of five
	 * ones): the poll's AND changes immediate, not length.  Inside PPCR_SPCFLAGS_POLL_MASK. */
	SPCFLAG_CPU_TERMINAL_UNWIND = 1u << 31,
};

/* Lock-free spcflags using std::atomic (P0d).
 * Optimization from the upstream PERFORMANCE_AUDIT.md (rcarmo/macemu-jit)
 * which identified spinlock-based spcflags as a bottleneck on RPi.  The VBL
 * timer thread sets TRIGGER_INTERRUPT from a signal handler at 60 Hz; the old
 * spinlock serialized every set/clear with the dispatch loop's polling reads.
 * Atomics eliminate the lock overhead entirely.  CPU score +4% (62.7→65.2). */
class basic_spcflags
{
	std::atomic<uint32> mask;

public:

	basic_spcflags()
		{ init(); }

	/* The mask is a control-plane wake/dispatch word, never the publication
	 * vehicle for associated data. Profiler requests and interrupt sources use
	 * their own acquire/locked contracts before consumption. Keep these polls
	 * relaxed; a future flag whose bit is the sole payload handoff must instead
	 * add acquire at its consuming read. See issue #717. */

	void init()
		{ mask.store(0, std::memory_order_relaxed); }

	bool empty() const
		{ return (mask.load(std::memory_order_relaxed) == 0); }

	bool test(uint32 v) const
		{ return (mask.load(std::memory_order_relaxed) & v); }

	/* Use only when this bit is also the wake-up edge for separately published
	 * payload. The acquire pairs with set()'s release so clearing the bit cannot
	 * strand an older mailbox value on the CPU thread. */
	bool test_acquire(uint32 v) const
		{ return (mask.load(std::memory_order_acquire) & v); }

	void init(uint32 v)
		{ mask.store(v, std::memory_order_release); }

	uint32 get() const
		{ return mask.load(std::memory_order_relaxed); }

	uint32 set(uint32 v)
		{ return mask.fetch_or(v, std::memory_order_release); }

	void clear(uint32 v)
		{ mask.fetch_and(~v, std::memory_order_release); }
};

#endif /* SPCFLAGS_H */
