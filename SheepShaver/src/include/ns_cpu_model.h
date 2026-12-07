/*
 *  ns_cpu_model.h - Env-only diagnostic CPU model selection (#3599)
 *
 *  Option B maintainer decision (#3599): allow selecting a G3 (750) identity
 *  via the diagnostic environment variable alone, with no persistent pref,
 *  no CLI flag, and no SiliconSheep UI toggle so the supported product prefs
 *  contract stays G4-only.
 *
 *  Accepted values (case-insensitive for g3/g4):
 *    unset or ""  -> default G4 / MPC7400 (PVR 0x000c0000), byte-identical
 *    "g4", "7400" -> explicit G4 / MPC7400 (PVR 0x000c0000)
 *    "g3", "750"  -> diagnostic G3 / PPC750 (PVR 0x00080000)
 *  Any other non-empty value fails closed: callers must print
 *  "[CPU-MODEL] REFUSED ..." and exit(2) rather than silently falling back.
 *
 *  Pure portable header (no OS or emulator globals) so offline machine tests
 *  and both runtime engines share one contract.
 */
#ifndef NS_CPU_MODEL_H
#define NS_CPU_MODEL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum NsCpuModelKind {
	NS_CPU_MODEL_G4 = 0,
	NS_CPU_MODEL_G3 = 1,
};

struct NsCpuModelDecision {
	bool valid;
	bool explicit_set;
	NsCpuModelKind kind;
	uint32_t pvr;
	const char *model;
	const char *of_node;
	const char *of_name;
	const char *source;
	const char *raw;
};

static inline char ns_cpu_model_ascii_lower(char ch)
{
	if (ch >= 'A' && ch <= 'Z')
		return (char)(ch + ('a' - 'A'));
	return ch;
}

static inline bool ns_cpu_model_streq_ci(const char *a, const char *b)
{
	if (a == NULL || b == NULL)
		return false;
	while (*a != '\0' && *b != '\0') {
		if (ns_cpu_model_ascii_lower(*a) != ns_cpu_model_ascii_lower(*b))
			return false;
		++a;
		++b;
	}
	return *a == '\0' && *b == '\0';
}

/* True iff PVR identifies a PowerPC 750 / G3 (high 16 bits == 8). */
static inline bool ns_cpu_model_is_g3_pvr(uint32_t pvr)
{
	return (pvr >> 16) == 8u;
}

/* Core99 Open Firmware /cpus child node and "name" property derived from PVR. */
static inline const char *ns_cpu_model_of_node_name(uint32_t pvr)
{
	return ns_cpu_model_is_g3_pvr(pvr) ? "PowerPC,750@0" : "PowerPC,G4@0";
}

static inline const char *ns_cpu_model_of_name(uint32_t pvr)
{
	return ns_cpu_model_is_g3_pvr(pvr) ? "PowerPC,750" : "PowerPC,G4";
}

/* Explicit NS_FORCE_ALTIVEC=1 override used when OldWorld 'ppcf' injection is
 * requested despite a G3 PVR. Deliberately exact "1" so "0"/"off"/unset never
 * accidentally advertise AltiVec on a G3 diagnostic run. */
static inline bool ns_cpu_model_force_altivec_override(const char *force_altivec_env)
{
	return force_altivec_env != NULL && strcmp(force_altivec_env, "1") == 0;
}

/* OldWorld ROMs do not register Gestalt('ppcf'); force_altivec_idle_service()
 * injects it for G4 runs, but suppresses injection on G3 ((PVR >> 16) == 8)
 * unless NS_FORCE_ALTIVEC=1 explicitly overrides. */
static inline bool ns_cpu_model_allow_oldworld_ppcf_inject(uint32_t pvr,
                                                           const char *force_altivec_env)
{
	return !ns_cpu_model_is_g3_pvr(pvr) ||
	       ns_cpu_model_force_altivec_override(force_altivec_env);
}

/* True iff PPC instruction word is an AltiVec instruction (primary opcode 4,
 * or primary opcode 31 vector load/store/shift/data-stream XO). PowerPC 750 / G3
 * has no AltiVec unit and no dst/dstst/dss hints, so these must raise 0x700
 * PROGRAM illegal instead of executing or trapping F20 Vector Unavailable.
 * Pure predicate shared across decoder, JIT compile_one, and illegal handler;
 * mfspr/mtspr VRSAVE are separate SPR ops and not matched here. */
static inline bool ns_cpu_model_is_altivec_opcode(uint32_t op)
{
	const uint32_t primary = op >> 26;
	if (primary == 4u)
		return true;
	if (primary != 31u)
		return false;
	switch ((op >> 1) & 0x3ffu) {
	case 6u:   /* lvsl */
	case 38u:  /* lvsr */
	case 7u:   /* lvebx */
	case 39u:  /* lvehx */
	case 71u:  /* lvewx */
	case 103u: /* lvx */
	case 359u: /* lvxl */
	case 135u: /* stvebx */
	case 167u: /* stvehx */
	case 199u: /* stvewx */
	case 231u: /* stvx */
	case 487u: /* stvxl */
	case 342u: /* dst */
	case 374u: /* dstst */
	case 822u: /* dss */
		return true;
	default:
		return false;
	}
}

static inline NsCpuModelDecision ns_cpu_model_resolve(const char *env_val)
{
	NsCpuModelDecision d;
	d.valid = true;
	d.explicit_set = (env_val != NULL && env_val[0] != '\0');
	d.kind = NS_CPU_MODEL_G4;
	d.pvr = 0x000c0000u;
	d.model = "g4";
	d.of_node = "PowerPC,G4@0";
	d.of_name = "PowerPC,G4";
	d.source = d.explicit_set ? "env" : "default";
	d.raw = env_val;

	if (!d.explicit_set)
		return d;

	if (ns_cpu_model_streq_ci(env_val, "g4") || strcmp(env_val, "7400") == 0)
		return d;

	if (ns_cpu_model_streq_ci(env_val, "g3") || strcmp(env_val, "750") == 0) {
		d.kind = NS_CPU_MODEL_G3;
		d.pvr = 0x00080000u;
		d.model = "g3";
		d.of_node = "PowerPC,750@0";
		d.of_name = "PowerPC,750";
		return d;
	}

	d.valid = false;
	return d;
}

#endif /* NS_CPU_MODEL_H */
