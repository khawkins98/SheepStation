/*
 *  ns_guest_vm.h - the one resolved guest Virtual Memory policy (#3451, #1897)
 *
 *  WHAT (technical). NewWorld boots run StartVM (ptch 420) under one of two policies:
 *  - guest-controlled: StartVM runs unmodified, so the guest's saved Memory control panel
 *    setting decides (no saved record means the guest default, VM on);
 *  - hybrid: StartVM reads the saved setting as authored, but an ON outcome is declined
 *    through StartVM's own vmOffErr (-630) exit (ptch420_vm_off.h, the #1897 decision of
 *    2026-10-03).
 *  NS_M18_GUEST_VM_OFF picks the policy explicitly: a value starting with '0' is
 *  guest-controlled, any other non-empty value is hybrid. Unset (or empty) takes the SCOPED
 *  DEFAULT (maintainer decision 2026-11-28, #3451): guest-controlled exactly where Coherent
 *  VM-on is admitted today -- NewWorld, the Coherent execution lane, Coherent architecture
 *  with XLATE, exact v02.28, base-zero 128/256/512/768 MiB, and the prerequisites Coherent
 *  VM-on's WP3-K Stage 6 auto-arm needs (real Trampoline/NK entry, no legacy EDP redirect,
 *  no RAM producer probe). Everywhere else (including 64 MiB and 1024 MiB, where retail
 *  Mac OS 9 disables Virtual Memory at >= 1 GB) the default stays hybrid.
 *
 *  Behavioral oracle only (zero code imported): Ptolemy v1.0-gold
 *  (dadanobel/ptolemy, commit 0f2112f4686204bd01d5a381d0adaee706b013ab,
 *  product/InstallCore.swift:1190-1195) confirms Mac OS 9 disables Virtual Memory at >= 1 GB.
 *
 *  WHY one published decision (plain terms): the scope depends on the ROM identity and RAM
 *  size, which are only known after PatchROM. Several readers (architecture receipts, the
 *  Stage 6 auto-arm, the KDP/InfoRecord alias, the WP4 scope guards, the StartVM patch) used
 *  to read the env var themselves. If one of them kept the old "unset means VM off" rule
 *  while another honoured the new default, the emulator would arm VM-off machinery under a
 *  VM-on guest. So ns_architecture_finalize() decides once and every reader reads the result.
 *
 *  What the scope predicate does NOT establish: that the guest will actually start VM (that
 *  is the disk's saved setting), that VM-on is healthy on a medium or RAM size nobody has
 *  measured, or that the measured Coherent VM-on arms (#3381, #3386) cover every workload.
 *  It only mirrors the admission predicate Coherent VM-on already uses, so a default VM-on
 *  launch can never be one that an explicit NS_M18_GUEST_VM_OFF=0 would refuse or demote.
 *
 *  The decision below is pure (guest-free, unit-tested in machine/test_ns_architecture.cpp);
 *  main_unix.cpp gathers the inputs and publishes the result.
 */
#ifndef NS_GUEST_VM_H
#define NS_GUEST_VM_H

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "ns_architecture.h"

/* Inputs the scoped default reads, all final at ns_architecture_finalize(). */
struct ns_guest_vm_scope_inputs {
	bool newworld;          /* MachineProfileIsNewWorld() */
	bool coherent_lane;     /* the NATMEM_EMU seam selected an architecture (s_arch.selected) */
	ns_architecture_t arch; /* the architecture choice */
	bool xlate;             /* ns_xlate_requested: XLATE's startup interlock admitted the run */
	bool exact_v0228;       /* TrampolineLoaderActiveRomIsExactV0228() */
	uint32_t ram_base, ram_size;
	bool producer_only;     /* NewWorldRamProducerProbeRequested(): VM-on is refused there */
	bool trampoline, nk_supervisor; /* MachineFrontierGate(NS_M18_TRAMPOLINE / _NK_SUPERVISOR) */
	bool edp_redirect;      /* NS_M18_EDP_REDIRECT armed: the Stage 6 auto-arm refuses it */
};

struct ns_guest_vm_decision {
	bool guest_controlled;  /* true: StartVM unmodified; false: the hybrid regime */
	bool explicit_value;    /* NS_M18_GUEST_VM_OFF was set (non-empty) */
	/* NULL when in scope, else why the scoped default stays hybrid ("64MiB", ...). Filled
	 * for explicit values too, so a receipt can say what the default would have been. */
	const char *out_of_scope;
	/* The receipt source: "NS_M18_GUEST_VM_OFF=<value>" for explicit values (the =0 form is
	 * byte-identical to the pre-#3451 receipt that SiliconSheep and the e2e lanes parse),
	 * "default(scope=exact-v02.28/coherent/<N>MiB)" or "default(out-of-scope: <why>)". */
	char source[96];
};

/* Why the scoped default does not apply, or NULL when it does. Order is deliberate: the
 * first reason is the most fundamental, so a receipt names the cause a user can change. */
static inline const char *ns_guest_vm_scope_refusal(const ns_guest_vm_scope_inputs &s,
                                                    char *buf, size_t n)
{
	if (!s.newworld) return "not-NewWorld";
	if (!s.coherent_lane) return "no-coherent-lane";
	if (s.arch == NS_ARCHITECTURE_NEWCLASSIC) return "newclassic";
	if (s.arch != NS_ARCHITECTURE_COHERENT) return "not-coherent";
	if (!s.xlate) return "xlate-not-requested";
	if (!s.exact_v0228) return "rom-not-exact-v02.28";
	if (!NewWorldRamCoherentVmOnCapacity(s.ram_size)) {
		/* 64 MiB and 1024 MiB stay VM off (#3379 RAM policy; OS 9 disables VM at >= 1 GB). */
		snprintf(buf, n, "%uMiB", (unsigned)(s.ram_size >> 20));
		return buf;
	}
	if (s.ram_base != 0) return "ram-base-nonzero";
	if (s.producer_only) return "ram-producer-probe";
	if (!s.trampoline || !s.nk_supervisor) return "no-real-trampoline-nk-entry";
	if (s.edp_redirect) return "legacy-edp-redirect";
	return NULL;
}

/* The pure decision. `vm_off` is NS_M18_GUEST_VM_OFF (NULL = unset). An empty value counts
 * as unset, matching how NS_ARCHITECTURE and the `vmuf` dump treat empty. A value starting
 * with '0' is guest-controlled (ns_architecture_vm_on_requested, unchanged since #1198);
 * any other value is an explicit hybrid opt-out. `scratch` must outlive the decision when
 * the RAM size is the reason (it holds the "<N>MiB" text). */
static inline ns_guest_vm_decision ns_guest_vm_decide(const char *vm_off,
                                                      const ns_guest_vm_scope_inputs &s,
                                                      char *scratch, size_t scratch_n)
{
	ns_guest_vm_decision d;
	d.explicit_value = vm_off != NULL && vm_off[0] != '\0';
	d.out_of_scope = ns_guest_vm_scope_refusal(s, scratch, scratch_n);
	if (d.explicit_value) {
		d.guest_controlled = ns_architecture_vm_on_requested(vm_off);
		snprintf(d.source, sizeof d.source, "NS_M18_GUEST_VM_OFF=%.16s", vm_off);
	} else if (d.out_of_scope == NULL) {
		d.guest_controlled = true;
		snprintf(d.source, sizeof d.source, "default(scope=exact-v02.28/coherent/%uMiB)",
		         (unsigned)(s.ram_size >> 20));
	} else {
		d.guest_controlled = false;
		snprintf(d.source, sizeof d.source, "default(out-of-scope: %s)", d.out_of_scope);
	}
	return d;
}

/* ---- The published decision (defined in Unix/main_unix.cpp) ---------------------------
 * Written once by ns_architecture_finalize(), before the first guest instruction, and never
 * again. -1 = not resolved yet; 0 = hybrid regime; 1 = guest-controlled. A reader that runs
 * before publication must treat the state as pending, not as "VM off". */
extern "C" volatile int ns_guest_vm_published;
extern "C" char ns_guest_vm_published_source[96];

static inline bool ns_guest_vm_resolved(void) { return ns_guest_vm_published >= 0; }
/* Guest VM on: the published policy lets StartVM run as the guest asks. */
static inline bool ns_guest_vm_on(void) { return ns_guest_vm_published == 1; }

#endif /* NS_GUEST_VM_H */
