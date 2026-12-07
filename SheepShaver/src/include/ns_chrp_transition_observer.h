#ifndef NS_CHRP_TRANSITION_OBSERVER_H
#define NS_CHRP_TRANSITION_OBSERVER_H

/* #1516 live seams for the pure CHRP transition receipt.  The observer copies
 * only CPU architectural registers; it never reads guest memory or translates
 * an address. */
struct powerpc_registers;

#ifdef __cplusplus
extern "C" {
#endif

void ns_chrp_transition_entry_observe(const powerpc_registers *regs);
void ns_chrp_transition_rfi_pre_observe(const powerpc_registers *regs);
void ns_chrp_transition_rfi_post_observe(const powerpc_registers *regs);
void ns_chrp_transition_bat_observe(const powerpc_registers *regs,
	unsigned int spr, unsigned int value);
void ns_chrp_transition_later_observe(const powerpc_registers *regs);
void ns_chrp_transition_later_from_glue(void);
int ns_chrp_transition_is_armed_or_requested(void);

#ifdef __cplusplus
}
#endif

#endif
