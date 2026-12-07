// #3599: offline checks for the env-only diagnostic NS_CPU_MODEL resolver,
// Open Firmware /cpus naming helper, and OldWorld 'ppcf' injection policy.
#include "ns_cpu_model.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;
static int checks = 0;

static void expect(bool ok, const char *what)
{
	++checks;
	if (!ok) {
		++failures;
		fprintf(stderr, "FAIL: %s\n", what);
	}
}

static void expect_valid(const char *raw,
                         bool want_explicit,
                         NsCpuModelKind want_kind,
                         uint32_t want_pvr,
                         const char *want_model,
                         const char *want_node,
                         const char *want_name,
                         const char *want_source,
                         const char *label)
{
	const NsCpuModelDecision d = ns_cpu_model_resolve(raw);
	expect(d.valid, label);
	expect(d.explicit_set == want_explicit, label);
	expect(d.kind == want_kind, label);
	expect(d.pvr == want_pvr, label);
	expect(d.model != NULL && strcmp(d.model, want_model) == 0, label);
	expect(d.of_node != NULL && strcmp(d.of_node, want_node) == 0, label);
	expect(d.of_name != NULL && strcmp(d.of_name, want_name) == 0, label);
	expect(d.source != NULL && strcmp(d.source, want_source) == 0, label);
	expect(d.raw == raw, label);
}

int main(void)
{
	// Unset and empty stay on the default G4 (0x000c0000) identity.
	expect_valid(NULL, false, NS_CPU_MODEL_G4, 0x000c0000u,
	             "g4", "PowerPC,G4@0", "PowerPC,G4", "default", "NULL -> default g4");
	expect_valid("", false, NS_CPU_MODEL_G4, 0x000c0000u,
	             "g4", "PowerPC,G4@0", "PowerPC,G4", "default", "empty -> default g4");

	// Explicit G4 spellings.
	static const char *const g4_vals[] = {"g4", "G4", "7400"};
	for (size_t i = 0; i < sizeof(g4_vals) / sizeof(g4_vals[0]); ++i) {
		expect_valid(g4_vals[i], true, NS_CPU_MODEL_G4, 0x000c0000u,
		             "g4", "PowerPC,G4@0", "PowerPC,G4", "env", g4_vals[i]);
	}

	// Explicit G3 / 750 spellings.
	static const char *const g3_vals[] = {"g3", "G3", "750"};
	for (size_t i = 0; i < sizeof(g3_vals) / sizeof(g3_vals[0]); ++i) {
		expect_valid(g3_vals[i], true, NS_CPU_MODEL_G3, 0x00080000u,
		             "g3", "PowerPC,750@0", "PowerPC,750", "env", g3_vals[i]);
	}

	// Invalid non-empty values must fail closed rather than falling back silently.
	static const char *const bad_vals[] = {
		"g5", "604", "0x00080000", "PowerPC,750", "g3 ", " g3", "0", "off"
	};
	for (size_t i = 0; i < sizeof(bad_vals) / sizeof(bad_vals[0]); ++i) {
		const NsCpuModelDecision d = ns_cpu_model_resolve(bad_vals[i]);
		expect(!d.valid && d.explicit_set && d.raw == bad_vals[i], bad_vals[i]);
		expect(d.source != NULL && strcmp(d.source, "env") == 0, bad_vals[i]);
	}

	// PVR -> OF /cpus helper contract.
	expect(!ns_cpu_model_is_g3_pvr(0x000c0000u), "7400 is not G3");
	expect(!ns_cpu_model_is_g3_pvr(0x000c0209u), "7400 rev is not G3");
	expect(ns_cpu_model_is_g3_pvr(0x00080000u), "750 is G3");
	expect(ns_cpu_model_is_g3_pvr(0x00080301u), "750 rev is G3");
	expect(strcmp(ns_cpu_model_of_node_name(0x000c0000u), "PowerPC,G4@0") == 0, "G4 node");
	expect(strcmp(ns_cpu_model_of_name(0x000c0000u), "PowerPC,G4") == 0, "G4 name");
	expect(strcmp(ns_cpu_model_of_node_name(0x00080000u), "PowerPC,750@0") == 0, "750 node");
	expect(strcmp(ns_cpu_model_of_name(0x00080000u), "PowerPC,750") == 0, "750 name");

	// OldWorld 'ppcf' Gestalt injection gating: suppressed on G3 unless NS_FORCE_ALTIVEC=1.
	expect(ns_cpu_model_allow_oldworld_ppcf_inject(0x000c0000u, NULL), "G4 default injects");
	expect(ns_cpu_model_allow_oldworld_ppcf_inject(0x000c0000u, "0"), "G4 inject helper ignores 0");
	expect(!ns_cpu_model_allow_oldworld_ppcf_inject(0x00080000u, NULL), "G3 unset suppresses");
	expect(!ns_cpu_model_allow_oldworld_ppcf_inject(0x00080000u, ""), "G3 empty suppresses");
	expect(!ns_cpu_model_allow_oldworld_ppcf_inject(0x00080000u, "0"), "G3 0 suppresses");
	expect(!ns_cpu_model_allow_oldworld_ppcf_inject(0x00080000u, "off"), "G3 off suppresses");
	expect(!ns_cpu_model_allow_oldworld_ppcf_inject(0x00080000u, "2"), "G3 non-1 suppresses");
	expect(ns_cpu_model_allow_oldworld_ppcf_inject(0x00080000u, "1"), "G3 NS_FORCE_ALTIVEC=1 overrides");

	// G3 AltiVec opcode classification (v02.28 NK 0x00f113dc/e4 probe + vector/stream ops).
	expect(ns_cpu_model_is_altivec_opcode(0x7c00488eu), "lvewx (v02.28 NK probe)");
	expect(ns_cpu_model_is_altivec_opcode(0x7c00498eu), "stvewx (v02.28 NK probe)");
	expect(ns_cpu_model_is_altivec_opcode(0x7e00066cu), "dssall");
	expect(ns_cpu_model_is_altivec_opcode(0x7c6302acu), "dst");
	expect(ns_cpu_model_is_altivec_opcode(0x7c6002ecu), "dstst");
	expect(ns_cpu_model_is_altivec_opcode(0x7c01100cu), "lvsl");
	expect(ns_cpu_model_is_altivec_opcode(0x7c01104cu), "lvsr");
	expect(ns_cpu_model_is_altivec_opcode(0x7c01100eu), "lvebx");
	expect(ns_cpu_model_is_altivec_opcode(0x7c01104eu), "lvehx");
	expect(ns_cpu_model_is_altivec_opcode(0x7c0110ceu), "lvx");
	expect(ns_cpu_model_is_altivec_opcode(0x7c0112ceu), "lvxl");
	expect(ns_cpu_model_is_altivec_opcode(0x7c01110eu), "stvebx");
	expect(ns_cpu_model_is_altivec_opcode(0x7c01114eu), "stvehx");
	expect(ns_cpu_model_is_altivec_opcode(0x7c0111ceu), "stvx");
	expect(ns_cpu_model_is_altivec_opcode(0x7c0113ceu), "stvxl");
	expect(ns_cpu_model_is_altivec_opcode(0x10000484u), "primary-4 vor");
	expect(ns_cpu_model_is_altivec_opcode(0x10000604u), "primary-4 mfvscr");
	expect(!ns_cpu_model_is_altivec_opcode(0x60000000u), "nop not altivec");
	expect(!ns_cpu_model_is_altivec_opcode(0x7c7f42a6u), "mfpvr not altivec");
	expect(!ns_cpu_model_is_altivec_opcode(0x7c00002eu), "lwzx not altivec");
	expect(!ns_cpu_model_is_altivec_opcode(0x7c6042a6u), "mfvrsave not matched here");

	printf("test_ns_cpu_model: %s (%d checks, %d failures)\n",
	       failures ? "FAIL" : "PASS", checks, failures);
	return failures ? 1 : 0;
}
