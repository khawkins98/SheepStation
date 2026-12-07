/*
 * NS_M18_V0224_MMU_AUTH -- the default-OFF operator gate that admits the
 * NanoKernel v02.24 handler recipe onto the live guest-DSI and guest-ISI
 * routes (#1165).
 *
 * WHY A GATE AT ALL.  The v02.24 rows in guest_dsi_live.cpp and
 * guest_isi_live.cpp are MEASURED, but the pairing they unlock -- v02.24 with
 * the guest VM published -- has never completed a boot on this rig, because
 * until now the very first post-publish canonical-slow access aborted.  A gate
 * keeps the pinned v02.27/v02.28 baseline byte-identical while that pairing is
 * being characterised.  Flipping the default is the owner's call and belongs
 * with the heavy-finder profile decision, not here.
 *
 * WHY THE RECEIPT IS PRINTED FROM THE QUERY, not from a constructor or an
 * atexit hook.  Two failure modes are on record in this tree:
 *   - a default-off gate routed through MachineFrontierGate() is silently
 *     unarmable, so an operator who sets it sees no difference and no reason;
 *   - `[DUMP-DONE]` calls _exit(0), so a static-init atexit receipt is
 *     GUARANTEED to be skipped on every NS_TERM_DUMP boot -- which is every
 *     slot boot.
 * Emitting on the first authorization query is immune to both: the line
 * appears exactly when the gate is consulted, so its ABSENCE is itself a
 * finding ("the route was never reached") rather than an instrument artifact.
 *
 * The value semantics match MachineEnvFlag/ns_env_flag_on: unset, empty and
 * "0" are OFF; anything else is ON.  A presence-only getenv() would make
 * `FLAG=0` indistinguishable from `FLAG=1` and silently ignore a documented
 * opt-out (#481).
 */
#ifndef NK_V0224_MMU_AUTH_H
#define NK_V0224_MMU_AUTH_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* `route` is a short literal ("dsi" / "isi") naming which route asked.  Each
 * translation unit keeps its own latch, so both routes get their own receipt
 * and a report that names only one of them cannot be mistaken for both. */
/* One latch per translation unit, at namespace scope so a test can clear it.
 * -1 = not yet consulted. */
static int g_nk_v0224_mmu_auth_armed = -1;

/* TEST ONLY.  Drops the cached operator intent so a single process can
 * exercise both gate states.  Production never calls this: the intent is
 * process configuration and must not change under a running guest. */
static inline void NkV0224MmuAuthResetForTest(void)
{
	g_nk_v0224_mmu_auth_armed = -1;
}

static inline bool NkV0224MmuAuthArmed(const char *route)
{
	int &armed = g_nk_v0224_mmu_auth_armed;
	if (armed < 0) {
		const char *value = getenv("NS_M18_V0224_MMU_AUTH");
		armed = value != NULL && *value != '\0' &&
		        strcmp(value, "0") != 0 ? 1 : 0;
		fprintf(stderr,
		        "[V0224-MMU-AUTH] route=%s gate=%s -- v02.24 handler recipe %s\n",
		        route != NULL ? route : "?", armed ? "1" : "0",
		        armed ? "ADMITTED (default-off gate is ARMED)"
		              : "declined (default; set NS_M18_V0224_MMU_AUTH=1 to admit)");
		fflush(stderr);
	}
	return armed != 0;
}

#endif /* NK_V0224_MMU_AUTH_H */
