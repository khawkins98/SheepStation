/*
 *  vm_guest_buffer.h - #1695: resolve a GUEST-SUPPLIED buffer pointer for HLE code.
 *
 *  WHY (technical).  ReadMacInt, WriteMacInt, Mac2HostAddr and Host2Mac_memcpy are flat
 *  NATMEM accessors: host address = VMBaseDiff + guest address, no architectural
 *  translation and no bound.  That is sound only while every guest pointer handed to
 *  HLE code lies inside a host-backed region.  With guest VM ON it is not: the NK's
 *  logical space is ~1 GiB (VMLogicalPages = 0x3ff00) while RAMSize is 0x10000000, so
 *  a perfectly legal, mapped, dirty guest pointer can sit above the end of the NATMEM
 *  mapping.  #1691 is the measured instance -- the Finder handed ExtFSComm an icon
 *  output buffer at 0x102d5e00 (2.96 MiB past RAM, valid PTE, RPN 0x089a2000, R=1 C=1)
 *  and our 256-byte store walked off the mapping and took SIGSEGV, 5/5 byte-identical.
 *
 *  WHY (plain).  The guest gave us an address it knows how to find and we looked it up
 *  the wrong way, so we crashed instead of writing 256 bytes of icon.
 *
 *  WHAT THIS DOES NOT ESTABLISH.  A non-NULL result says the WHOLE span [addr, addr+len)
 *  resolves to host bytes we own *at the moment of the call*.  It does NOT establish that
 *  the guest intended that mapping, that the page is writable in the guest's permission
 *  model (PP is not consulted), that the mapping survives the caller's copy, or that a
 *  NULL result means the address is bogus -- a miss and an identity mapping above RAM are
 *  indistinguishable through pml_live_consult_ea(), so both fail closed.
 *
 *  RE-ENTRANCY CONTRACT.  This may WALK but must never FAULT.  Callers run from an EmulOp
 *  inside the 68k interpreter, where a DSI has nowhere to be delivered; every uncertainty
 *  therefore becomes a NULL return that the caller turns into an osErr, never an
 *  exception and never an abort.
 *
 *  Gated by NS_M18_HLE_GUEST_BUFFER_XLATE (#1691, #1695), DEFAULT ON since #1883;
 *  =0 is a temporary opt-out.  Call sites must consult ns_m18_hle_guest_buffer_xlate_on()
 *  first, so an opted-out run keeps the pre-#1691 flat access (semantically; see the
 *  gate=off banner for why it is not byte-identical).
 */

#ifndef NS_VM_GUEST_BUFFER_H
#define NS_VM_GUEST_BUFFER_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 1 unless NS_M18_HLE_GUEST_BUFFER_XLATE is "0" (default ON since #1883; unset,
 * empty, "1" and any other value arm it -- see vm_guest_buffer.cpp).
 * Latched on first call: #1634 measured an uncached getenv() at ~66% of the CPU
 * thread, so no gate reader in this tree may call getenv() per access.
 *
 * The FIRST call also prints the one-line [HLE-GUEST-BUFFER-XLATE] gate=ARMED|off
 * banner.  Call it once from subsystem init even when you do not need the answer
 * yet (ExtFSInit does), so that "the gate was off" in a control run rests on an
 * in-band witness rather than on a launch-time env list -- the #1604/#1605
 * "unprinted is not zero" trap.  The banner does NOT establish that any call site
 * was ever reached; that is what the per-call witness is for. */
int ns_m18_hle_guest_buffer_xlate_on(void);

/* Why vm_guest_buffer_host_ex() answered as it did.  A bare SERVED/REFUSED pair is
 * not an instrument: the three live hypotheses on #1703 (data translation off inside
 * an EmulOp; a consult miss; our own contiguity / physical-span checks rejecting a
 * mapping we hold) all present identically as "REFUSED".  These codes separate them,
 * and nothing in the emulator branches on them -- they are for the log only. */
enum {
	VMGB_SERVED_HOST_REGION = 0,  /* whole span inside a declared host-backed region */
	VMGB_SERVED_TRANSLATED,       /* whole span translated, physical span inside RAM */
	VMGB_REFUSED_ZERO_LEN,        /* len == 0: refused rather than guessed */
	VMGB_REFUSED_WRAP,            /* span wraps the 32-bit guest space */
	VMGB_REFUSED_MMIO,            /* an endpoint is trapped device space */
	VMGB_REFUSED_MMU_INACTIVE,    /* NO LONGER RETURNED since #2017 (see FLAT_NO_MMU);
	                               * kept so the numbering and log names stay stable */
	VMGB_REFUSED_DR_OFF,          /* MSR[DR]=0 here; see hypothesis 2 on #1703 */
	VMGB_REFUSED_NO_TRANSLATION,  /* consult returned the EA unchanged (miss OR identity) */
	VMGB_REFUSED_DISCONTIGUOUS,   /* a later page of the span did not follow the first */
	VMGB_REFUSED_PHYS_UNBACKED,   /* translated, but the physical span is not inside RAM */
	VMGB_SERVED_FLAT_NO_MMU,      /* #2017: no paged MMU, so the flat pointer IS the
	                               * answer (vm_guest_buffer_policy.h step 4) */
	VMGB_REFUSED_INVALID_INTENT,
	VMGB_REFUSED_ROM_WRITE,
	VMGB_REASON_COUNT
};

/* 1 for a refusal that no guest MMU state can cause: an empty span, a wrapping
 * span, or trapped device space.  These are refused identically on every arm, so
 * a caller that SKIPS WORK on a refusal prints them without a budget (#2017); the
 * paged-MMU refusals, which a VM-on Finder produces once per icon resource, stay
 * budgeted and are counted in the [HLE-GUEST-SPAN] REPORT instead. */
static inline int vm_guest_buffer_refusal_is_arm_independent(int reason)
{
	return reason == VMGB_REFUSED_ZERO_LEN || reason == VMGB_REFUSED_WRAP ||
	       reason == VMGB_REFUSED_MMIO;
}

/* Stable short name for a VMGB_* code, for log lines.  Never NULL. */
const char *vm_guest_buffer_reason_name(int reason);

/* Host pointer for the whole guest span [addr, addr+len), or NULL if we cannot
 * serve every byte of it.  len is the extent the CALLER is about to touch and is
 * REQUIRED: a buffer may begin inside RAM and cross out of it, and a start-only
 * check passes that case.  (Compare vm_do_get_real_address_width()'s own note that
 * width-0 callers walking past a page end are "NOT established".)  len == 0 is
 * refused rather than guessed. */
uint8_t *vm_guest_buffer_host(uint32_t addr, uint32_t len);

/* As above, and additionally reports WHY.  *out_reason receives a VMGB_* code.
 * *out_pa receives the physical base when one was resolved (the translated paths,
 * and the two refusals that happen after a successful first-page consult), and 0
 * otherwise -- 0 therefore means "not resolved", not "physical address zero".
 * *out_arch is a diagnostic CROSS-CHECK that does not affect the answer: on a
 * slow-path refusal it is 1 when the architectural walk (pml_live_translate_arch_data,
 * which reports a miss AS a miss) does find a mapping and 0 when it does not, which
 * is the one bit separating "our consult is blind here" from "there is nothing to
 * find"; it is -1 when the cross-check was not run.  Either out pointer may be NULL. */
uint8_t *vm_guest_buffer_host_ex(uint32_t addr, uint32_t len, int *out_reason,
                                 uint32_t *out_pa, int *out_arch);

/* Synchronous access intent, not guest PP permission. Main's resolver above
 * remains authoritative: PP is still unconsulted and RAM/SheepMem keep their
 * existing aliases. Typed writes additionally refuse the declared ROM area.
 * A pointer expires before nested guest execution; reacquire after return.
 * UNKNOWN is solely the compatibility value for unchanged legacy wrappers. */
enum { VMGB_ACCESS_UNKNOWN = 0, VMGB_ACCESS_READ, VMGB_ACCESS_WRITE, VMGB_ACCESS_READWRITE };
uint8_t *vm_guest_buffer_host_access_ex(uint32_t addr, uint32_t len, int access,
    int *out_reason, uint32_t *out_pa, int *out_arch);

/* Optional precheck hook (default NULL) when an active HLE translation layer
 * (Coherent Memory) owns DR=1 guest address resolution.
 * Returns:
 *   0 = refused cleanly (caller sets *out_reason / *out_pa)
 *   1 = pass-through (not in HLE scope, or aperture/MMIO/EDP; keep existing route)
 *   2 = resolved contiguous guest RAM span (*out_pa set); slow-path above-RAM VM
 *       spans use this to translate without falling back to the legacy consult. */
typedef int (*vmgb_span_precheck_fn)(uint32_t addr, uint32_t len,
                                     int *out_reason, uint32_t *out_pa);
extern vmgb_span_precheck_fn vmgb_hle_span_precheck;

typedef int (*vmgb_span_precheck_access_fn)(uint32_t addr, uint32_t len, int access,
                                            int *out_reason, uint32_t *out_pa);
extern vmgb_span_precheck_access_fn vmgb_hle_span_precheck_access;

#ifdef __cplusplus
}

// Thread-local access intent handoff between vm_guest_buffer_host_access_ex()
// and vm_guest_buffer_host_ex() without altering vm_guest_buffer_host_ex()'s ABI.
inline int vmgb_pending_access_exchange(int next_access)
{
	thread_local int tls_pending_access = VMGB_ACCESS_UNKNOWN;
	const int prev = tls_pending_access;
	tls_pending_access = next_access;
	return prev;
}

inline int vmgb_pending_access_current(void)
{
	const int cur = vmgb_pending_access_exchange(VMGB_ACCESS_UNKNOWN);
	(void)vmgb_pending_access_exchange(cur);
	return cur;
}
#endif

#endif
