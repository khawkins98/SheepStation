/*
 *  gfxaccel.h - Bounded Native QuickDraw 2D acceleration for SheepStation Display
 *
 *  Copyright (C) 2026 Ken Hawkins
 *
 *  This program is free software; you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License as published by
 *  the Free Software Foundation; either version 2 of the License, or
 *  (at your option) any later version.
 */

#ifndef GFXACCEL_H
#define GFXACCEL_H

#include "sysdeps.h"
#include "ns_diagnostics_gate.h"

struct NqdGuestFallbackRegs {
	uint32 r4;
	uint32 r5;
	uint32 r6;
	uint32 r7;
	uint32 r8;
	uint32 r9;
};

// MSR-aware Native QuickDraw hooks called from sheepshaver_glue.cpp with the
// live trapping PowerPC MSR (ns_guest_msr_ppc()).
extern bool NQD_sync_hook_ctx(uint32 p, uint32 msr);
extern bool NQD_bitblt_hook_ctx(uint32 p, uint32 msr);
extern bool NQD_fillrect_hook_ctx(uint32 p, uint32 msr);
extern bool NQD_unknown_hook_ctx(uint32 p, uint32 msr);

// Replacement acclDrawProc handlers. Return false when the host completed the
// draw; return true and populate *fb_out (volatile r4..r9) when the resident
// SheepMem PPC wrapper must execute the pure-guest PowerPC MSR[DR]=1 fallback
// loop with zero host CallMacOS re-entry and zero dropped pixels.
extern bool NQD_bitblt_ctx(uint32 p, uint32 msr, NqdGuestFallbackRegs *fb_out);
extern bool NQD_fillrect_ctx(uint32 p, uint32 msr, NqdGuestFallbackRegs *fb_out);
extern bool NQD_invrect_ctx(uint32 p, uint32 msr);

// Lifecycle hooks wired at ThunksInit(), the native video DoDriverIO ABI
// boundary, VM snapshot restore, and same-PID NewWorld machine restart
// (SheepResetNewWorldBootLatches).
extern bool NQDInitResidentBridge(void);
extern void NQDOnNativeDriverIO(uint32 import_table, uint32 command_code,
                                uint32 command_kind, int16 driver_err);
extern void NQDOnSnapshotRestore(uint32 import_table);
extern void NQDResetForRestart(void);

#if NS_ENABLE_DIAGNOSTICS
// Read-only phase snapshot hook invoked by RPC_METHOD_PROFILE_PHASE (START=1,
// STOP=2) so startup patterned-fill counters are separated from steady-state
// interaction windows without altering admission or drawing semantics.
extern "C" void NQDOnProfilePhase(int action, uint64_t epoch);
#endif

#endif /* GFXACCEL_H */
