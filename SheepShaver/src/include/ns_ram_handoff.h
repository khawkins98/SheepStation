#ifndef NS_RAM_HANDOFF_H
#define NS_RAM_HANDOFF_H

#include <stdint.h>
#include <stdio.h>

template <typename FailFn, typename QuitFn>
static inline bool ns_ram_handoff_admit_impl(
    bool newworld,
    uint32_t ram_size,
    bool producer_only,
    bool loaded,
    bool staged,
    bool published,
    const char *(*failure_fn)(bool, bool, bool, bool),
    bool (*requires_pagemap_fn)(uint32_t),
    FailFn set_fatal_exit_code,
    QuitFn request_force_quit)
{
    const bool required = newworld &&
        (requires_pagemap_fn(ram_size) || producer_only);
    const char *failure = failure_fn(required, loaded, staged, published);
    if (!failure)
        return true;
    // Guest-owned maps and mandatory-stop captures have no forge fallback.
    // A failed preparation must not let a diagnostic execute the legacy stub.
    // Sticky host quit is checked by jump_to_rom before emul_ppc can execute.
    fprintf(stderr, "[RAM] REFUSED before execution: %s\n", failure);
    set_fatal_exit_code(78);
    request_force_quit();
    return false;
}

template <typename InitFn, typename QuitRequestedFn, typename StopRequestedFn, typename EmulFn>
static inline void ns_ram_jump_to_rom_impl(
    uint32_t entry,
    InitFn init_fn,
    QuitRequestedFn quit_requested,
    StopRequestedFn stop_requested,
    EmulFn emul_fn)
{
    init_fn();
    /* A close or NS_TERM_DUMP drain can arrive after the window/thread exists
     * but before ppc_cpu does. The producer's unwind call is then necessarily a
     * no-op, so re-check its sticky intent after CPU construction and do not
     * enter guest execution. If the request races after this check, ppc_cpu
     * exists and the normal execution-return request owns the remaining window. */
    if (quit_requested() || stop_requested())
        return;
    emul_fn(entry);
}

#endif
