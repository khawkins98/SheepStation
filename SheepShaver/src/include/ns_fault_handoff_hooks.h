/*
 *  ns_fault_handoff_hooks.h - execution-hook linkage for the default-off #1603 fault
 *  hand-off ring (NS_FAULT_HANDOFF_RING, defined in ppc-execute.cpp).
 *
 *  WHY a header for two declarations: ppc-cpu.cpp's lane audit
 *  (SheepShaver/tools/lane-visibility-audit.py) treats a file-scope prototype in
 *  ppc-cpu.cpp as an unverifiable call site; declaring them here keeps the two real hook
 *  sites the only occurrences it derives.
 */
#ifndef NS_FAULT_HANDOFF_HOOKS_H
#define NS_FAULT_HANDOFF_HOOKS_H

#include <cstdint>

struct powerpc_registers;

/* Set once by the DSI path when the armed ring latches; the hooks test only this byte. */
extern "C" uint8_t ns_fault_handoff_latched;
/* lane 0 = canonical ijit block entry, 1 = interpreted PPC, 2 = interpreted 68k DR arena. */
extern "C" void ns_fault_handoff_note_exec(unsigned lane, uint32_t pc, const struct powerpc_registers *r);

#endif /* NS_FAULT_HANDOFF_HOOKS_H */
