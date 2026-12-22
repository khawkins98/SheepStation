/*
 *  machine_restart.h - S1/HEAVY memory aliases, same-PID restart & snapshot host
 *
 *  SheepShaver (C) Christian Bauer and Marc Hellwig
 */

#ifndef MACHINE_RESTART_H
#define MACHINE_RESTART_H

#include "sysdeps.h"

#if defined(__APPLE__) && defined(__MACH__) && defined(__aarch64__)
bool ns_m18_map_arena_alias(void);
bool ns_m18_build_natmem_logical(void);
bool ns_m18_build_natmem_emu(void);
void ns_m18_seed_emu_lowmem(uint64 emu_base);
bool ns_s1_build_alias(uint64 emu_base);
bool ns_s1_reset_boot(void);
void ns_s1_set_terminal_failure(void);
#endif

extern "C" uint64 ns_m18_natmem_emu_base;
extern "C" uint64 ns_m18_natmem_logical_base;
extern "C" uint64 ns_m18_natmem_emu_topup(uint32 guest_addr, uint32 guest_end);

bool ns_newworld_reset_machine(void);
void snapshot_register_runtime_host(void);
void ns_architecture_select(void);
extern "C" volatile uint32_t ns_s1_jit_mode;

#endif /* MACHINE_RESTART_H */
