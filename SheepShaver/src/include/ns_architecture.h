/*
 *  ns_architecture.h - NewSheep's system-architecture setting (#2871)
 *
 *  One user-presentable setting names how the NewWorld lane runs Mac OS: the pref
 *  `architecture` or the env NS_ARCHITECTURE (the env wins, as NS_WINDOW_TITLE beats the
 *  `title` pref). Two values (Routed Memory was retired in #2871 Phase C):
 *
 *  - `coherent` -- COHERENT MEMORY, the default since #2871. The real Trampoline, Open
 *    Firmware and NanoKernel run, and every guest access (interpreter, legacy JIT, ijit,
 *    host HLE inside a DR=1 handler) goes through one software address translation that
 *    follows the guest's own page tables (#1621's software TLB, NS_M18_XLATE; contract in
 *    guest_xlate.h). The emulator and Mac OS agree on where every page lives, so nothing
 *    has to be reconciled after the fact.
 *  - `newclassic` -- NEW CLASSIC, the experimental host-reconstructed kernel (#2851, the
 *    `newclassic` machine profile, machine/pseudo_kernel.cpp). Selecting it maps to that
 *    profile in MachineConfigResolve; pseudo_kernel.cpp defines the capability hook
 *    ns_architecture_newclassic_available() (weak default false in main_unix.cpp, which
 *    refuses before guest execution in a build without it). New Classic owns everything
 *    that value then does, including its own VM policy (guest VM off).
 *
 *  Any other value (including retired `routed`) is refused with a receipt and treated as
 *  unset (Coherent Memory).
 *
 *  This header is the pure half of the decision: what the launch configuration asks for.
 *  main_unix.cpp owns the effects (the newclassic refusal right after MachineConfigInit,
 *  the XLATE request at the NATMEM_EMU seam, and the [ARCHITECTURE] receipts). Guest-free
 *  so every branch unit-tests offline (SheepShaver/src/machine/test_ns_architecture.cpp).
 */
#ifndef NS_ARCHITECTURE_H
#define NS_ARCHITECTURE_H

#include <string.h>
#include <stdint.h>
#include "newworld_ram_capacity.h"

enum ns_architecture_t {
	NS_ARCHITECTURE_COHERENT = 0,
	NS_ARCHITECTURE_NEWCLASSIC = 2,
};

/* The launch inputs the choice reads. NULL = unset. */
struct ns_architecture_env {
	const char *env;      /* NS_ARCHITECTURE (wins when non-empty) */
	const char *pref;     /* the `architecture` pref */
	const char *vm_off;   /* NS_M18_GUEST_VM_OFF: a leading '0' is an EXPLICIT VM-on request */
	const char *xlate;    /* NS_M18_XLATE: kept in struct for compatibility; ignored when retired */
};

struct ns_architecture_choice {
	ns_architecture_t arch;
	/* Why: "default", "env" (NS_ARCHITECTURE), "pref" (`architecture`). */
	const char *source;
	/* The value that was given, or NULL when unset. */
	const char *value;
	/* A value other than coherent/newclassic (including retired routed): ignored, default used. */
	bool refused_value;
	/* `coherent` was named explicitly. */
	bool explicit_coherent;
};

/* An EXPLICIT guest VM-on request: NS_M18_GUEST_VM_OFF is non-empty and starts with '0'.
 * #3451: this is no longer "is guest VM on". An unset value takes the scoped default
 * (guest-controlled inside Coherent VM-on's admission, hybrid elsewhere), which needs the ROM
 * identity and RAM size, so it is resolved once by ns_architecture_finalize() and published
 * (ns_guest_vm.h: ns_guest_vm_on()). Every reader of "is VM on" reads that.
 * NOT established: whether the guest's own Memory control panel setting then actually
 * starts VM. */
static inline bool ns_architecture_vm_on_requested(const char *vm_off)
{
	return vm_off != NULL && vm_off[0] == '0';
}

/* The pure choice. Order matters and is deliberate:
 *  1. The value: NS_ARCHITECTURE when non-empty, else the `architecture` pref.
 *  2. `newclassic` is returned as asked; whether it can run is a build capability that
 *     main_unix.cpp checks (refusal before guest execution when absent).
 *  3. `coherent` selects Coherent Memory explicitly.
 *  4. Any other value (including retired `routed`) is refused and treated as unset,
 *     selecting Coherent Memory (`source = "default"`, `refused_value = true`).
 * What this does NOT decide: whether XLATE's own startup/runtime interlock admits the run;
 * main_unix.cpp and ppc-execute.cpp check those and fail closed if refused. */
static inline ns_architecture_choice ns_architecture_choose(const ns_architecture_env &e)
{
	ns_architecture_choice c;
	c.arch = NS_ARCHITECTURE_COHERENT;
	c.source = "default";
	c.value = NULL;
	c.refused_value = false;
	c.explicit_coherent = false;
	const char *given_source = NULL;
	if (e.env != NULL && e.env[0] != '\0') {
		c.value = e.env;
		given_source = "env";
	} else if (e.pref != NULL && e.pref[0] != '\0') {
		c.value = e.pref;
		given_source = "pref";
	}
	if (c.value != NULL && strcmp(c.value, "newclassic") == 0) {
		c.arch = NS_ARCHITECTURE_NEWCLASSIC;
		c.source = given_source;
		return c;
	}
	if (c.value != NULL && strcmp(c.value, "coherent") == 0) {
		c.source = given_source;
		c.explicit_coherent = true;
	} else if (c.value != NULL) {
		c.refused_value = true;
	}
	return c;
}

static inline const char *ns_architecture_name(ns_architecture_t a)
{
	return a == NS_ARCHITECTURE_NEWCLASSIC ? "newclassic" : "coherent";
}

// Final execution admission, after XLATE interlocks and ROM binding. A valid
// size or sealed compatibility plan alone cannot establish this runtime scope.
struct ns_architecture_ram_scope {
    uint32_t base, size;
    ns_architecture_t architecture;
    bool exact_rom, xlate, vm_off, consistent_top, carve;
    bool default_parcel, default_staging, trampoline, nk_supervisor;
};
typedef ns_architecture_ram_scope ns_architecture_ram512_scope;

static inline const char *ns_architecture_ram_refusal(const ns_architecture_ram_scope &s,
    bool producer_only)
{
    if (s.base != 0 || !NewWorldRamGuestPageMapCapacity(s.size, producer_only))
        return "base-zero qualified RAM or bounded producer diagnostic required";
    if (!s.exact_rom) return "exact v02.28 required";
    if (s.architecture != NS_ARCHITECTURE_COHERENT || !s.xlate) return "effective Coherent/XLATE required";
    if (!s.vm_off) {
        // Non-256 MiB guest VM-on is admitted for the qualified capacities
        // (128/512 MiB), never in producer-only diagnostic mode and never on 64 MiB.
        if (producer_only || !NewWorldRamCoherentVmOnCapacity(s.size))
            return "guest VM off required";
    }
    if (!s.consistent_top || !s.carve) return "NK-consistent top/carve required";
    if (!s.default_parcel || !s.default_staging) return "default parcel/staging required";
    if (!s.trampoline || !s.nk_supervisor) return "real Trampoline/NK entry required";
    return NULL;
}
static inline const char *ns_architecture_ram512_refusal(const ns_architecture_ram512_scope &s)
{
    // Retain the old narrow API contract while common admission grows.
    if (s.size != 0x20000000u) return "512 MiB required by legacy scope API";
    return ns_architecture_ram_refusal(s, false);
}

#endif /* NS_ARCHITECTURE_H */
