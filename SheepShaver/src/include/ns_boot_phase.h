/* One-shot host-monotonic NewWorld phase markers for #536.
 *
 * This is measurement plumbing, not a readiness producer. Callers mark only
 * authentic transitions they already own; the helper never advances guest
 * state and is inert unless NS_BOOT_PHASES is explicitly enabled. */
#ifndef NS_BOOT_PHASE_H
#define NS_BOOT_PHASE_H

#ifdef __cplusplus
extern "C" {
#endif

void ns_boot_phase_mark(const char *name);

#ifdef __cplusplus
}
#endif

#endif
