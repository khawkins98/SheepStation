/*
 *  machine_profile.cpp - Machine Layer profile selection
 *  See docs/planning/MACHINE-LAYER-PLAN.md (M0) and include/machine_profile.h.
 */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <strings.h>

#include "machine_profile.h"
#include "newworld_nk_layout.h"
#include "newworld_ram_capacity.h"

#ifndef MACHINE_PROFILE_STANDALONE_TEST
#include "sysdeps.h"
#include "prefs.h"
#include "guest_settings_bridge.h"
#endif

static MachineConfig g_config = {
	MACHINE_PARAVIRTUAL, 0, false, false, false, false, false, false, false,
	MACHINE_FORM_DESKTOP, MACHINE_CAPABILITY_FAITHFUL, false, MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF,
	false, false,
	{true, MACHINE_SWITCH_DEFAULT, "default"},
	{true, MACHINE_SWITCH_DEFAULT, "default"},
	{true, MACHINE_SWITCH_DEFAULT, "default"},
	{true, MACHINE_SWITCH_DEFAULT, "default"},
	true, {false, MACHINE_SWITCH_DEFAULT, "default"},
	false, false, false, false, false, false, false, false, false, false,
	false, true, true, false,
	"", "", "", "",
	false, "",
	false, kMachineExperimentalTauDefaultTempC,
	false
};
#ifndef MACHINE_PROFILE_STANDALONE_TEST
static bool g_config_initialized = false;
#endif

// Keep this literal catalog machine-readable: test_graduated_gate_consistency.py
// cross-checks it against every production reader and the published inventory.
static const char *const k_graduated_gates[] = {
	"NS_CUDA_SR_TIMER",
	// #1650/#1909: back ExtFS's drive-queue refNum -63 with a live .Disk at unit 62.
	// NS_LOWMEM_ZERO_CANONICAL depends on it (see the reader in sheepshaver_glue.cpp).
	"NS_EXTFS_DISK_UNIT62",
	// #1151 performance chain, graduated together (see the block comment above
	// each reader): NS_GDM_SPAN_ONCE / NS_MMIO_SPAN_FAST / NS_MMIO_SPAN_HULL
	// are the span predicates, NS_IJIT_CACHE is strictly downstream of them.
	// docs/newworld-boot/I1151-GATES-COMBINED.md validated the FOUR AS ONE
	// configuration; do not graduate or revert one without the others.
	"NS_GDM_SPAN_ONCE",
	"NS_IJIT_CACHE",
	// #1166: joined scalar FAST arms use the same certified live-session words;
	// this gate changes block shape, with NS_IJIT_JOIN_SCALAR=0 as the escape.
	"NS_IJIT_JOIN_SCALAR",
	"NS_JIT_MMIO_SITE_BINARY_SEARCH",
	"NS_JIT_MMIO_SITE_DIRECT",
	// #1858: guest $0 holds the hardware word 0xFFC10000 (requires NS_EXTFS_DISK_UNIT62).
	"NS_LOWMEM_ZERO_CANONICAL",
	"NS_M18_ADB_HLE_BRIDGE",
	"NS_M18_CFGINFO_MIRROR",
	"NS_M18_DEV_AWACS",
	"NS_M18_DEV_USB",
	"NS_M18_DISPLAY_DEVICE",
	"NS_M18_DTBASE_PROPAGATE",
	"NS_M18_LIVE_KDP",
	"NS_M18_MMCB_MAP",
	"NS_M18_NK_KDP_LIVE",
	"NS_M18_NK_MEM_CARVE",
	"NS_M18_NK_SUPERVISOR",
	"NS_M18_NW_DISK_AUTOMOUNT",
	"NS_M18_NW_NO_CLASSIC_VIAINT",
	"NS_M18_OFCI_AAPL_INTERRUPTS",
	"NS_M18_OFCI_ADB",
	"NS_M18_OFCI_CHOSEN_IHANDLES",
	"NS_M18_OFCI_COMPAT",
	"NS_M18_OFCI_CPU_PROPS",
	"NS_M18_OFCI_IC_CELLS2",
	"NS_M18_OFCI_IC_PHANDLE",
	"NS_M18_OFCI_INTERRUPTS",
	"NS_M18_OFCI_MACHINE_ID",
	"NS_M18_OFCI_MACIO_ADDR",
	"NS_M18_OFCI_MACIO_CELLS",
	"NS_M18_PAGED_MMU",
	"NS_M18_POWERMGR_PARCEL",
	"NS_M18_TRAMPOLINE",
	"NS_M18_USB_HID_MOUSE",
	"NS_MMIO_SPAN_FAST",
	"NS_MMIO_SPAN_HULL",
	"NS_NW_DEC_PUBLISHED",
	"NS_NW_DR_R0_INVARIANT",
	"NS_NW_EE_RISER",
	"NS_NW_FE1F_SURFACE",
	"NS_NW_HOST_IRQ",
	"NS_NW_MM_POOL",
	"NS_NW_MM_SWITCH",
	"NS_NW_SC_SURFACE",
	"NS_NW_TM_TRAPS",
	// Ps selection drawing is bound only at the supported renderer consumer.
	// Register here so the latched machine policy can enable it; an unknown
	// name fails closed and would silently drop Finder's selection outlines.
	"NS_RAGE128_MONO_INVERT32",
};
static_assert(sizeof(k_graduated_gates) / sizeof(k_graduated_gates[0]) <= 64,
              "MachineConfig graduated_gate_bits capacity exceeded");

static bool parse_one(const char *s, MachineProfile *out)
{
	if (s == NULL)
		return false;
	if (strcmp(s, "paravirtual") == 0) { *out = MACHINE_PARAVIRTUAL; return true; }
	if (strcmp(s, "newworld") == 0)    { *out = MACHINE_NEWWORLD;    return true; }
	if (strcmp(s, "newclassic") == 0) { *out = MACHINE_NEWCLASSIC; return true; }
	return false;
}

const char *MachineProfileName(MachineProfile profile)
{
	switch (profile) {
	case MACHINE_NEWWORLD:    return "newworld";
	case MACHINE_NEWCLASSIC: return "newclassic";
	default:                  return "paravirtual";
	}
}

static bool parse_form_factor_one(const char *s, MachineFormFactor *out)
{
	if (s == NULL)
		return false;
	if (strcasecmp(s, "desktop") == 0 || strcasecmp(s, "powermac") == 0) {
		*out = MACHINE_FORM_DESKTOP;
		return true;
	}
	if (strcasecmp(s, "laptop") == 0 || strcasecmp(s, "powerbook") == 0) {
		*out = MACHINE_FORM_LAPTOP;
		return true;
	}
	return false;
}

const char *MachineFormFactorName(MachineFormFactor form_factor)
{
	return form_factor == MACHINE_FORM_LAPTOP ? "laptop" : "desktop";
}

MachineFormFactor MachineFormFactorParse(const char *pref,
                                         const char *env_form_factor,
                                         MachineProfile profile,
                                         const char **warning)
{
	if (warning)
		*warning = NULL;
	MachineFormFactor form = MACHINE_FORM_DESKTOP;
	bool chosen = false;

	if (env_form_factor != NULL && *env_form_factor != '\0') {
		if (parse_form_factor_one(env_form_factor, &form)) {
			chosen = true;
		} else if (warning) {
			*warning = "NS_MACHINE_FORM_FACTOR has an unknown value (expected desktop|laptop) - ignored";
		}
	}
	if (!chosen && pref != NULL && *pref != '\0') {
		if (parse_form_factor_one(pref, &form)) {
			chosen = true;
		} else if (warning && *warning == NULL) {
			*warning = "machine_form_factor pref has an unknown value (expected desktop|laptop) - using desktop";
		}
	}
	if (form == MACHINE_FORM_LAPTOP && profile != MACHINE_NEWWORLD) {
		if (warning)
			*warning = "laptop machine_form_factor requires newworld profile - forcing desktop";
		return MACHINE_FORM_DESKTOP;
	}
	return form;
}

static bool parse_capability_one(const char *s, MachineCapabilityProfile *out)
{
	if (s == NULL)
		return false;
	if (strcmp(s, "faithful") == 0) {
		*out = MACHINE_CAPABILITY_FAITHFUL;
		return true;
	}
	if (strcmp(s, "enhanced") == 0) {
		*out = MACHINE_CAPABILITY_ENHANCED;
		return true;
	}
	return false;
}

const char *MachineCapabilityName(MachineCapabilityProfile capability)
{
	return capability == MACHINE_CAPABILITY_ENHANCED ? "enhanced" : "faithful";
}

MachineCapabilityProfile MachineCapabilityParse(const char *pref,
                                                const char *env_capability,
                                                MachineProfile profile,
                                                const char **warning)
{
	if (warning)
		*warning = NULL;
	MachineCapabilityProfile cap = MACHINE_CAPABILITY_FAITHFUL;

	// Missing and malformed values never opt in: a non-empty malformed env
	// overrides pref and fails closed to faithful rather than falling through
	// to a persisted enhanced pref.
	if (env_capability != NULL && *env_capability != '\0') {
		if (!parse_capability_one(env_capability, &cap)) {
			if (warning)
				*warning = "NS_MACHINE_CAPABILITY has an unknown value (expected faithful|enhanced) - using faithful";
			return MACHINE_CAPABILITY_FAITHFUL;
		}
	} else if (pref != NULL && *pref != '\0') {
		if (!parse_capability_one(pref, &cap)) {
			if (warning)
				*warning = "machine_capability pref has an unknown value (expected faithful|enhanced) - using faithful";
			return MACHINE_CAPABILITY_FAITHFUL;
		}
	}

	if (cap == MACHINE_CAPABILITY_ENHANCED && profile != MACHINE_NEWWORLD) {
		if (warning)
			*warning = "enhanced machine_capability requires newworld profile - forcing faithful";
		return MACHINE_CAPABILITY_FAITHFUL;
	}
	return cap;
}

MachineProfile MachineProfileParse(const char *pref, const char *env_machine,
                                   bool legacy_nw_trampoline, const char **warning)
{
	if (warning)
		*warning = NULL;
	MachineProfile p;

	// 1. NS_MACHINE env: explicit, wins over everything.
	if (env_machine != NULL && *env_machine != '\0') {
		if (parse_one(env_machine, &p))
			return p;
		*warning = "NS_MACHINE has an unknown value (expected paravirtual|newworld|newclassic) - ignored";
		// fall through to the next source
	}

	// 2. The "machine" pref (registered in Task 2 with default "paravirtual").
	//
	// ORDERING FIX (#481): this used to come AFTER the deprecated NS_NW_TRAMPOLINE alias,
	// so the alias silently outranked an explicit declaration. That was not academic --
	// ss-slot-boot.sh PRESETS NS_NW_TRAMPOLINE=1 for every boot, so any profile that
	// declared an OldWorld machine still ran the NEWWORLD machine layer, and an OldWorld
	// ROM boot then faulted on NewWorld-only geometry (0x68ff4xxx). An explicit statement
	// of intent must beat a deprecated alias, not lose to it.
	if (pref != NULL && *pref != '\0') {
		if (parse_one(pref, &p)) {
			if (legacy_nw_trampoline && p != MACHINE_NEWWORLD)
				*warning = "NS_NW_TRAMPOLINE=1 disagrees with the explicit 'machine' pref - "
				           "the pref wins (NS_NW_TRAMPOLINE is deprecated; unset it)";
			return p;
		}
		*warning = "machine pref has an unknown value (expected paravirtual|newworld|newclassic) - using paravirtual";
	}

	// 3. Legacy NS_NW_TRAMPOLINE: deprecated alias for the newworld profile. Consulted
	// when neither higher-priority source names a recognized profile, so old recipes survive.
	if (legacy_nw_trampoline) {
		*warning = "NS_NW_TRAMPOLINE is deprecated - use NS_MACHINE=newworld or the 'machine' pref";
		return MACHINE_NEWWORLD;
	}

	// 4. Default.
	return MACHINE_PARAVIRTUAL;
}

bool MachineEnvValueIsOff(const char *v)
{
	static const char *const k_off[] = { "0", "off", "false", "no" };
	if (v == NULL)
		return false;
	for (unsigned i = 0; i < sizeof(k_off) / sizeof(k_off[0]); i++)
		if (strcasecmp(v, k_off[i]) == 0)
			return true;
	return false;
}

bool MachineEnvFlag(const char *name)
{
	const char *v = getenv(name);
	return v != NULL && *v != '\0' && strcmp(v, "0") != 0;
}

// A reviewed NewWorld-default frontier gate. An explicit env wins (non-"0" = on,
// "0" = off, so per-gate A/B still works); otherwise the gate defaults ON for the
// NewWorld profile. Paravirtual is never defaulted on, so the working 8.6 boot is
// untouched. The default lives in one reader instead of being reimplemented per site.
// NS_M18_HEAVY_68K=0 remains the documented LIGHT contingency.
bool MachineFrontierGateForProfile(MachineProfile profile,
                                   const char *env_value)
{
	// Explicit env wins.  "0", "off", "false" and "no" (any case) are the off spellings,
	// the same set for every default-on switch (the graduated selectors, the lazy-switch
	// gates and NS_GUEST_CLOCK's host opt-out), so `=off` can never silently arm one.
	if (env_value != NULL && *env_value != '\0')
		return !MachineEnvValueIsOff(env_value);
	return profile == MACHINE_NEWWORLD;          // default ON for NewWorld
}

bool MachineFrontierGate(const char *name)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	// Standalone OF fixtures deliberately mutate their synthetic environment
	// between cases; production never takes this branch.
	return MachineFrontierGateForProfile(CurrentMachineProfile(), getenv(name));
#else
	return MachineConfigGraduatedGateEnabled(g_config, name);
#endif
}

unsigned MachineGraduatedGateCount(void)
{
	return (unsigned)(sizeof(k_graduated_gates) / sizeof(k_graduated_gates[0]));
}

const char *MachineGraduatedGateName(unsigned index)
{
	return index < MachineGraduatedGateCount() ? k_graduated_gates[index] : NULL;
}

bool MachineGraduatedGateKnown(const char *name)
{
	if (name == NULL)
		return false;
	for (unsigned i = 0; i < MachineGraduatedGateCount(); i++)
		if (strcmp(name, k_graduated_gates[i]) == 0)
			return true;
	return false;
}

bool MachineConfigGraduatedGateEnabled(const MachineConfig &config,
                                       const char *name)
{
	if (name == NULL)
		return false;
	for (unsigned i = 0; i < MachineGraduatedGateCount(); i++)
		if (strcmp(name, k_graduated_gates[i]) == 0)
			return (config.graduated_gate_bits & (UINT64_C(1) << i)) != 0;
	return false;
}

bool MachineHeavy68kEnabledForProfile(MachineProfile profile,
                                      const char *heavy_env_value,
                                      const char *legacy_light_env_value)
{
	// Pre-frontier launch recipes used LIGHT_68K=0 to force HEAVY. Preserve that
	// precedence in the single policy accessor so substrate setup and downstream
	// dispatch cannot disagree when old and new selectors are both present.
	if (profile == MACHINE_NEWWORLD && legacy_light_env_value != NULL &&
	    strcmp(legacy_light_env_value, "0") == 0)
		return true;
	return MachineFrontierGateForProfile(profile, heavy_env_value);
}

bool MachineHeavy68kEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineHeavy68kEnabledForProfile(
	        CurrentMachineProfile(), getenv("NS_M18_HEAVY_68K"),
	        getenv("NS_M18_LIGHT_68K"));
#else
	return g_config.heavy_68k;
#endif
}

bool MachineNativeDisplayEnabled(void)
{
	return MachineFrontierGate("NS_M18_DISPLAY_DEVICE");
}

bool MachineAtiDisplayProbeEnabled(void)
{
	/*
	 * Keep this default-off selector explicit rather than adding it to the
	 * graduated NewWorld-default catalog.  Its consumers are confined to the
	 * Core99 tree and NewWorld PCI wiring, so the raw flag is also testable by
	 * the standalone OF-CI fixture without manufacturing process profile state.
	 */
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineEnvFlag("NS_M18_DEV_ATI");
#else
	return g_config.ati_display_probe;
#endif
}

bool MachineAtiAperturesEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineAtiDisplayProbeEnabled() &&
	       MachineEnvFlag("NS_M18_ATI_APERTURES");
#else
	return g_config.ati_apertures;
#endif
}

bool MachineAtiAgpTopologyEnabled(void)
{
	/* Round 32 proves native ATI and OHCI cannot both own the one
	 * DriverServices handler behind NewSheep's source-0x1d wire-OR. Keep the
	 * replacement topology indivisible and default-off: an OF-only reparent or
	 * IRQ-only reroute would describe hardware the config model does not expose. */
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNativeDisplayEnabled() &&
	       MachineAtiDisplayProbeEnabled() &&
	       MachineEnvFlag("NS_M18_ATI_AGP_TOPOLOGY");
#else
	return g_config.ati_agp_topology;
#endif
}

bool MachineAtiR100IdentityEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineEnvFlag("NS_EXPERIMENTAL_ATI_R100_IDENTITY");
#else
	return g_config.ati_r100_identity;
#endif
}

bool MachineAtiRage128PsIdentityEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineEnvFlag("NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY");
#else
	return g_config.ati_rage128ps_identity;
#endif
}

const char *MachineSheepStationDisplayAccelName(
	MachineSheepStationDisplayAccel mode)
{
	switch (mode) {
	case MACHINE_SHEEPSTATION_DISPLAY_ACCEL_PROBE:
		return "probe";
	case MACHINE_SHEEPSTATION_DISPLAY_ACCEL_ON:
		return "on";
	default:
		return "off";
	}
}

void MachineSheepStationDisplayResolve(
	MachineProfile profile,
	bool native_display_enabled,
	bool ati_display_probe_enabled,
	const char *env_display,
	const char *env_accel,
	bool *out_display_enabled,
	MachineSheepStationDisplayAccel *out_accel_mode,
	const char **warning)
{
	if (warning)
		*warning = NULL;
	if (out_display_enabled)
		*out_display_enabled = false;
	if (out_accel_mode)
		*out_accel_mode = MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF;

	bool want_display = false;
	bool display_explicit_off = false;
	bool display_invalid = false;
	if (env_display != NULL && *env_display != '\0') {
		if (strcmp(env_display, "1") == 0) {
			want_display = true;
		} else if (MachineEnvValueIsOff(env_display)) {
			display_explicit_off = true;
		} else {
			display_invalid = true;
			if (warning)
				*warning = "NS_SHEEPSTATION_DISPLAY has an unknown value (expected 0|1|off) - using off";
		}
	}

	MachineSheepStationDisplayAccel want_accel =
	        MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF;
	if (env_accel != NULL && *env_accel != '\0') {
		if (strcasecmp(env_accel, "probe") == 0) {
			want_accel = MACHINE_SHEEPSTATION_DISPLAY_ACCEL_PROBE;
		} else if (strcasecmp(env_accel, "on") == 0 ||
		           strcmp(env_accel, "1") == 0) {
			want_accel = MACHINE_SHEEPSTATION_DISPLAY_ACCEL_ON;
		} else if (!MachineEnvValueIsOff(env_accel)) {
			if (warning && *warning == NULL)
				*warning = "NS_SHEEPSTATION_DISPLAY_ACCEL has an unknown value (expected off|probe|on) - using off";
		}
	}

	// Standard Display stays strictly unprobed and unaccelerated: an explicit
	// NS_SHEEPSTATION_DISPLAY=0|off (or invalid value) vetoes
	// NS_SHEEPSTATION_DISPLAY_ACCEL=probe|on, whereas ACCEL=probe|on alone
	// implies SheepStation Display identity.
	if (display_explicit_off) {
		if (want_accel != MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF &&
		    warning && *warning == NULL)
			*warning = "NS_SHEEPSTATION_DISPLAY_ACCEL ignored because NS_SHEEPSTATION_DISPLAY is explicitly off";
		return;
	}
	if (display_invalid)
		return;
	if (want_accel != MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF)
		want_display = true;

	if (!want_display)
		return;

	if (profile != MACHINE_NEWWORLD || !native_display_enabled) {
		if (warning && *warning == NULL)
			*warning = "SheepStation Display requires the newworld profile with NS_M18_DISPLAY_DEVICE enabled - forcing off";
		return;
	}

	// Enforce one display adapter policy per cold boot: ATI probe ownership
	// WITHHOLDS the Sheep native NDRV, so SheepStation Display identity or NDRV
	// dispatch probing cannot run alongside NS_M18_DEV_ATI=1.
	if (ati_display_probe_enabled) {
		if (warning && *warning == NULL)
			*warning = "NS_SHEEPSTATION_DISPLAY/ACCEL conflicts with NS_M18_DEV_ATI=1 - keeping ATI display probe and forcing SheepStation Display off";
		return;
	}

	if (out_display_enabled)
		*out_display_enabled = want_display;
	if (out_accel_mode)
		*out_accel_mode = want_accel;
}

bool MachineSheepStationDisplayEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	bool display_on = false;
	const MachineProfile effective_profile =
	        MachineNativeDisplayEnabled() ? MACHINE_NEWWORLD : CurrentMachineProfile();
	MachineSheepStationDisplayResolve(
	        effective_profile, MachineNativeDisplayEnabled(),
	        MachineAtiDisplayProbeEnabled(),
	        getenv("NS_SHEEPSTATION_DISPLAY"),
	        getenv("NS_SHEEPSTATION_DISPLAY_ACCEL"),
	        &display_on, NULL, NULL);
	return display_on;
#else
	return g_config.sheepstation_display;
#endif
}

MachineSheepStationDisplayAccel MachineSheepStationDisplayAccelMode(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	MachineSheepStationDisplayAccel accel =
	        MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF;
	const MachineProfile effective_profile =
	        MachineNativeDisplayEnabled() ? MACHINE_NEWWORLD : CurrentMachineProfile();
	MachineSheepStationDisplayResolve(
	        effective_profile, MachineNativeDisplayEnabled(),
	        MachineAtiDisplayProbeEnabled(),
	        getenv("NS_SHEEPSTATION_DISPLAY"),
	        getenv("NS_SHEEPSTATION_DISPLAY_ACCEL"),
	        NULL, &accel, NULL);
	return accel;
#else
	return g_config.sheepstation_display_accel;
#endif
}

bool MachineSheepStationDisplayAccelProbeEnabled(void)
{
	return MachineSheepStationDisplayEnabled() &&
	       MachineSheepStationDisplayAccelMode() ==
	       MACHINE_SHEEPSTATION_DISPLAY_ACCEL_PROBE;
}

bool MachineSheepStationDisplayAccelEnabled(void)
{
	return MachineSheepStationDisplayEnabled() &&
	       MachineSheepStationDisplayAccelMode() ==
	       MACHINE_SHEEPSTATION_DISPLAY_ACCEL_ON;
}

bool MachineDevAwacsEnabled(void)
{
	return MachineFrontierGate("NS_M18_DEV_AWACS");
}

NewWorldMemoryBounds NewWorldMemoryBoundsForReserve(uint32_t ram_base,
                                                    uint32_t ram_size,
                                                    uint32_t reserve_bytes)
{
	const uint32_t reserve = ram_size < reserve_bytes ? ram_size : reserve_bytes;
	NewWorldMemoryBounds bounds;
	bounds.physical_top = ram_base + ram_size;
	bounds.usable_size = ram_size - reserve;
	bounds.usable_top = ram_base + bounds.usable_size;
	return bounds;
}

NewWorldBootMemoryPlan NewWorldBootMemoryPlanFor(uint32_t ram_base, uint32_t ram_size)
{
	NewWorldBootMemoryPlan plan = {};
	if (ram_base != 0 || !NewWorldRamQualifiedCapacity(ram_size))
		return plan;
	const NewWorldNkLayout layout = NewWorldV0228QualifiedKernelLayoutFor(ram_size);
	if (!layout.valid || layout.usable_bytes > ram_size)
		return plan;
	plan.valid = true;
	plan.capacity = ram_size;
	// The real Trampoline's own PageMap is authoritative under Coherent
	// Memory. A guessed nondefault packed alias would be a second, competing map.
	// Keep the existing 256 MiB alias/bytes unchanged for its legacy consumers.
	plan.legacy_logical_alias_required = ram_size == 0x10000000u;
	// Every admitted size uses the same captured topology and NK arithmetic.
	// A model for an unadmitted bank table is not product admission.
	plan.nk_reserve_bytes = ram_size - layout.usable_bytes;
	return plan;
}

uint32_t NewWorldNkReserveBytesFor(uint32_t ram_base, uint32_t ram_size,
                                   bool nk_consistent)
{
	/* The exact boot plan owns the top. The v02.28 algorithm and captured
	 * Trampoline banks determine each admitted size's reserve, not a per-size
	 * literal. 256/512/768/1024 live top parity is retained; smaller-size live
	 * parity is a separate acceptance gate. Unknown layouts retain the legacy
	 * fallback instead of extrapolating banks or scaling a reserve. */
	const NewWorldBootMemoryPlan plan = NewWorldBootMemoryPlanFor(ram_base, ram_size);
	if (nk_consistent && plan.valid)
		return plan.nk_reserve_bytes;
	return NEWWORLD_NK_RESERVE_BYTES;
}

bool NewWorldNkConsistentTopEnabled(void)
{
	/* Latched once: BootGlobs (main.cpp), the ROM patch, the sealed plan and the glue
	 * all ask, at different times, and a mid-run answer change would hand the 68k side
	 * and the forge NKSystemInfo two different tops.
	 * DEFAULT ON since the #1665 A/B (v02.28 x VM off x 9.2.2 ISO, n=2+2, one binary:
	 * every run READY and authentic POWERDOWN with $AF0=0000; the only differences were
	 * BufPtr 0x1dd000 lower and the band [0x0fa23000,0x0fc00000) empty at exit).
	 * "0" is the retained rollback control and restores the fixed 4 MiB byte for byte;
	 * "1" or unset arms; any other value is refused with a receipt and keeps the default.
	 * WHY: the 68k side was told about 1.86 MiB the NK never maps.  We serve DR=1 flat, so
	 * the band worked here, but a real MMU would fault on it, and any lane that translates
	 * through the NK map (VM-on routes, GetPhysical-driven DMA) would not agree with it.
	 * NOT established: VM-on arms, other RAM sizes, or that any past failure came from it. */
	static int cached = -1;
	if (cached < 0) {
		const char *v = getenv("NS_NW_NK_CONSISTENT_TOP");
		const bool set = v != NULL && *v != '\0';
		const bool on = set && strcmp(v, "1") == 0;
		const bool off = set && strcmp(v, "0") == 0;
		cached = off ? 0 : 1;
		if (set && !on && !off)
			fprintf(stderr, "[NK-CONSISTENT-TOP] REFUSED NS_NW_NK_CONSISTENT_TOP=%s "
			        "(only 1 or 0); default kept\n", v);
		fprintf(stderr, "[NK-CONSISTENT-TOP] mode=%s source=%s (#1665; 1 publishes the "
		        "modeled NK usable top for the admitted capacity, 0 keeps the fixed "
		        "4 MiB reserve)\n", cached ? "nk-consistent" : "fixed-4MiB",
		        (on || off) ? "env" : "default");
		fflush(stderr);
	}
	return cached == 1;
}

uint32_t NewWorldNkReserveBytes(uint32_t ram_base, uint32_t ram_size)
{
	const bool want = NewWorldNkConsistentTopEnabled();
	const uint32_t reserve = NewWorldNkReserveBytesFor(ram_base, ram_size, want);
	static bool s_not_applied_printed = false;
	if (want && reserve == NEWWORLD_NK_RESERVE_BYTES && !s_not_applied_printed) {
		s_not_applied_printed = true;
		fprintf(stderr, "[NK-CONSISTENT-TOP] NOT applied: no measured NK top for "
		        "ram_base=%08x ram_size=%08x; fixed 4 MiB reserve kept\n",
		        ram_base, ram_size);
		fflush(stderr);
	}
	return reserve;
}

NewWorldMemoryBounds NewWorldMemoryBoundsFor(uint32_t ram_base,
                                             uint32_t ram_size,
                                             bool reserve_nk_memory)
{
	return NewWorldMemoryBoundsForReserve(ram_base, ram_size,
		reserve_nk_memory ? NewWorldNkReserveBytes(ram_base, ram_size) : 0u);
}

bool NewWorld512ProducerProbeRequested(void)
{
	const char *value = getenv("NS_NW_RAM512_PRODUCER_ONLY");
	return value && strcmp(value, "1") == 0;
}


bool NewWorldRamProducerProbeRequested(void)
{
    const char *value = getenv("NS_NW_RAM_PRODUCER_ONLY");
    return (value && strcmp(value, "1") == 0) || NewWorld512ProducerProbeRequested();
}

bool NewWorldRamProducerProbeAllowedFor(uint32_t ram_base, uint32_t ram_size)
{
    // The legacy flag must not silently acquire new capacity semantics, even
    // when combined with the generic switch. This is observation-only admission.
    return NewWorldRamProducerProbeRequested() && ram_base == 0 &&
        NewWorldRamProducerCapacity(ram_size) &&
        (!NewWorld512ProducerProbeRequested() || ram_size == 0x20000000u);
}

NewWorldPhysicalGeometry NewWorldPhysicalGeometryFor(uint32_t ram_base,
                                                      uint32_t ram_size)
{
	NewWorldPhysicalGeometry geometry = {};
	/* This is the measured Core99 256 MiB layout.  Fail closed for other
	 * configurations instead of silently inventing a bank table. */
	if (ram_base != 0 || ram_size != 0x10000000u)
		return geometry;
	geometry.valid = true;
	geometry.physical_size = 0x10000000u;
	geometry.usable_size = 0x0fc00000u;
	geometry.logical_size = 0x0fc00000u;
	geometry.bank_count = 2;
	geometry.banks[0] = { 0x00000000u, 0x00000000u, 0x00f00000u };
	geometry.banks[1] = { 0x01000000u, 0x00f00000u, 0x0ed00000u };
	geometry.nk_hole_start = 0x00f00000u;
	geometry.nk_hole_size = 0x00100000u;
	geometry.nk_reserve_start = 0x0fd00000u;
	geometry.nk_reserve_size = 0x00300000u;
	return geometry;
}

bool NewWorldExperimental128AliasProbeGeometryFor(
	const char *probe_value, uint32_t ram_base, uint32_t ram_size,
	NewWorldPhysicalGeometry *geometry)
{
	/* This is intentionally not a case in NewWorldPhysicalGeometryFor(): the
	 * probe has one literal opt-in and one exact tuple because its candidate is
	 * a measurement hypothesis, not a machine-model fact. Keeping it separate
	 * prevents a future caller from obtaining 128 MiB support by omission. */
	if (!geometry || !probe_value || strcmp(probe_value, "1") != 0 ||
	    ram_base != 0 || ram_size != 0x08000000u)
		return false;

	NewWorldPhysicalGeometry candidate = {};
	candidate.valid = true;
	candidate.physical_size = 0x08000000u;
	candidate.usable_size = 0x07c00000u;
	candidate.logical_size = 0x07c00000u;
	candidate.bank_count = 2;
	candidate.banks[0] = { 0x00000000u, 0x00000000u, 0x00f00000u };
	candidate.banks[1] = { 0x01000000u, 0x00f00000u, 0x06d00000u };
	candidate.nk_hole_start = 0x00f00000u;
	candidate.nk_hole_size = 0x00100000u;
	candidate.nk_reserve_start = 0x07d00000u;
	candidate.nk_reserve_size = 0x00300000u;
	*geometry = candidate;
	return true;
}

static bool NewWorldRangeConvert(const NewWorldPhysicalGeometry &geometry,
                                 uint32_t address, uint32_t size,
                                 bool logical_to_physical, uint32_t *converted)
{
	if (!geometry.valid || !converted || size == 0)
		return false;
	const uint64_t end = uint64_t(address) + size;
	if (end > 0x100000000ULL)
		return false;
	for (uint32_t i = 0; i < geometry.bank_count; ++i) {
		const NewWorldPhysicalBank &bank = geometry.banks[i];
		const uint32_t source = logical_to_physical
			? bank.logical_start : bank.physical_start;
		if (address >= source && end <= uint64_t(source) + bank.size) {
			*converted = (logical_to_physical
				? bank.physical_start : bank.logical_start) + (address - source);
			return true;
		}
	}
	return false;
}

bool NewWorldLogicalToPhysical(const NewWorldPhysicalGeometry &geometry,
                               uint32_t logical, uint32_t size,
                               uint32_t *physical)
{
	return NewWorldRangeConvert(geometry, logical, size, true, physical);
}

bool NewWorldPhysicalToLogical(const NewWorldPhysicalGeometry &geometry,
                               uint32_t physical, uint32_t size,
                               uint32_t *logical)
{
	return NewWorldRangeConvert(geometry, physical, size, false, logical);
}

bool NewWorldSystemInfoPrefixValidFor(uint32_t ram_size,
                                      uint32_t physical_size,
                                      uint32_t usable_size,
                                      uint32_t logical_size)
{
	const uint32_t page_mask = 0x0fffu;
	return ram_size != 0 && physical_size != 0 && usable_size != 0 &&
	       logical_size != 0 && physical_size <= ram_size &&
	       usable_size <= physical_size && logical_size <= usable_size &&
	       ((physical_size | usable_size | logical_size) & page_mask) == 0;
}

NewWorldLegacyMemorySizes NewWorldLegacyMemorySizesFor(
        uint32_t ram_base, uint32_t ram_size, bool reserve_nk_memory,
        uint32_t logical_top, uint32_t physical_top)
{
	NewWorldLegacyMemorySizes sizes = { false, 0, 0 };
	const NewWorldMemoryBounds bounds =
	        NewWorldMemoryBoundsFor(ram_base, ram_size, reserve_nk_memory);
	if (physical_top != bounds.usable_top || logical_top < ram_base ||
	    logical_top > physical_top)
		return sizes;
	sizes.valid = true;
	sizes.logical_size = logical_top - ram_base;
	sizes.physical_size = physical_top - ram_base;
	return sizes;
}

bool MachineUsesMMIOBusParse(MachineProfile p, const char *env_mmio_bus)
{
	return p == MACHINE_NEWWORLD ||
	       (env_mmio_bus && *env_mmio_bus != '\0' && strcmp(env_mmio_bus, "0") != 0);
}

static void MachineCopyEnvString(char *dst, size_t dst_sz, const char *src)
{
	if (!dst || dst_sz == 0)
		return;
	if (!src || !src[0]) {
		dst[0] = '\0';
		return;
	}
	std::snprintf(dst, dst_sz, "%s", src);
}

static MachineSwitchPolicy MachineBinary01PolicyParse(const char *e,
                                                      bool default_on,
                                                      bool invalid_fallback)
{
	MachineSwitchPolicy p = {};
	if (!e) {
		p.enabled = default_on;
		p.source = MACHINE_SWITCH_DEFAULT;
		std::snprintf(p.raw_value, sizeof(p.raw_value), "default");
		return p;
	}
	if (std::strcmp(e, "1") == 0) {
		p.enabled = true;
		p.source = MACHINE_SWITCH_ON_ENV;
		std::snprintf(p.raw_value, sizeof(p.raw_value), "1");
		return p;
	}
	if (std::strcmp(e, "0") == 0) {
		p.enabled = false;
		p.source = MACHINE_SWITCH_OFF_ENV;
		std::snprintf(p.raw_value, sizeof(p.raw_value), "0");
		return p;
	}
	p.enabled = invalid_fallback;
	p.source = MACHINE_SWITCH_REFUSED;
	std::snprintf(p.raw_value, sizeof(p.raw_value), "%s", e);
	return p;
}

static bool MachineNonZeroString(const char *e)
{
	return e && e[0] && std::strcmp(e, "0") != 0;
}

static bool MachineNonZeroChar0(const char *e)
{
	return e && e[0] && e[0] != '0';
}

static bool MachineLiteralOne(const char *e)
{
	return e && std::strcmp(e, "1") == 0;
}

static bool MachineDriverOverlayParse(const char *e)
{
	return !(e && std::strcmp(e, "0") == 0);
}

static bool MachineStartlibParse(const char *e)
{
	return !MachineEnvValueIsOff(e);
}

MachineSwitchPolicy MachineAtaPerDeviceIntrqPolicy(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineBinary01PolicyParse(std::getenv("NS_M18_ATA_PER_DEVICE_INTRQ"), true, true);
#else
	return g_config.ata_per_device_intrq;
#endif
}

MachineSwitchPolicy MachineAtaPowerCmdsPolicy(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineBinary01PolicyParse(std::getenv("NS_M18_ATA_POWER_CMDS"), true, true);
#else
	return g_config.ata_power_cmds;
#endif
}

MachineSwitchPolicy MachineAtapiDmaPolicy(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineBinary01PolicyParse(std::getenv("NS_M18_ATAPI_DMA"), true, false);
#else
	return g_config.atapi_dma;
#endif
}

MachineSwitchPolicy MachineAtaDiskDmaPolicy(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineBinary01PolicyParse(std::getenv("NS_M18_ATA_DISK_DMA"), true, false);
#else
	return g_config.ata_disk_dma;
#endif
}

bool MachineDevAtaEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroChar0(std::getenv("NS_M18_DEV_ATA"));
#else
	return g_config.dev_ata;
#endif
}

bool MachineDevAtapiEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroChar0(std::getenv("NS_M18_DEV_ATAPI"));
#else
	return g_config.dev_atapi;
#endif
}

bool MachineAtapiDmaEnabled(void)
{
	return MachineAtapiDmaPolicy().enabled;
}

bool MachineAtaDiskDmaEnabled(void)
{
	return MachineAtaDiskDmaPolicy().enabled;
}

bool MachineAtaDriverOverlayEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineDriverOverlayParse(std::getenv("NS_ATA_DRIVER_OVERLAY"));
#else
	return g_config.ata_driver_overlay;
#endif
}

MachineSwitchPolicy MachineAtapiPacingPolicy(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineBinary01PolicyParse(std::getenv("NS_ATAPI_PACING"), false, false);
#else
	return g_config.atapi_pacing;
#endif
}

bool MachineAtapiPacingEnabled(void)
{
	return MachineAtapiPacingPolicy().enabled;
}

bool MachineOfciDisplayEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroString(std::getenv("NS_M18_OFCI_DISPLAY"));
#else
	return g_config.ofci_display;
#endif
}

bool MachineDisplayPciEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroChar0(std::getenv("NS_M18_DISPLAY_PCI"));
#else
	return g_config.display_pci;
#endif
}

bool MachinePciScanEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroChar0(std::getenv("NS_M18_PCI_SCAN"));
#else
	return g_config.pci_scan;
#endif
}

bool MachineOfciCompatDriversEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroString(std::getenv("NS_M18_OFCI_COMPAT_DRIVERS"));
#else
	return g_config.ofci_compat_drivers;
#endif
}

bool MachineKeylargoAtaParcelEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroChar0(std::getenv("NS_M18_KEYLARGO_ATA_PARCEL"));
#else
	return g_config.keylargo_ata_parcel;
#endif
}

bool MachineCofbParcelEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroChar0(std::getenv("NS_M18_COFB_PARCEL"));
#else
	return g_config.cofb_parcel;
#endif
}

bool MachineOfciEsccTopologyEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroString(std::getenv("NS_M18_OFCI_ESCC_TOPOLOGY"));
#else
	return g_config.ofci_escc_topology;
#endif
}

bool MachineOfciClaimTopdownEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroString(std::getenv("NS_M18_OFCI_CLAIM_TOPDOWN"));
#else
	return g_config.ofci_claim_topdown;
#endif
}

bool MachineDiskBootdevEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroString(std::getenv("NS_M18_DISK_BOOTDEV"));
#else
	return g_config.disk_bootdev;
#endif
}

bool MachineDiskServeEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineNonZeroString(std::getenv("NS_M18_DISK_SERVE"));
#else
	return g_config.disk_serve;
#endif
}

bool MachineNdrvStage1Enabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	const char *e = std::getenv("NS_M18_NDRV_STAGE1");
	return e != NULL;
#else
	return g_config.ndrv_stage1;
#endif
}

bool MachineOfciPathsEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineDriverOverlayParse(std::getenv("NS_M18_OFCI_PATHS"));
#else
	return g_config.ofci_paths;
#endif
}

bool MachineIiBootDiskStartlibEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineStartlibParse(std::getenv("NS_II_BOOT_DISK_STARTLIB"));
#else
	return g_config.ii_boot_disk_startlib;
#endif
}

bool MachineVideoInlineEscapeEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineLiteralOne(std::getenv("NS_VIDEO_INLINE_ESCAPE"));
#else
	return g_config.video_inline_escape;
#endif
}

const char *MachineClaimBaseRaw(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	const char *e = std::getenv("NS_M18_CLAIM_BASE");
	return (e && e[0]) ? e : NULL;
#else
	return g_config.claim_base_raw[0] ? g_config.claim_base_raw : NULL;
#endif
}

const char *MachineVideoAaplInterruptsRaw(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	const char *e = std::getenv("NS_M18_VIDEO_AAPL_INTERRUPTS");
	return (e && e[0]) ? e : NULL;
#else
	return g_config.video_aapl_interrupts[0] ? g_config.video_aapl_interrupts : NULL;
#endif
}

const char *MachineOfciBootpathRaw(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	const char *e = std::getenv("NS_M18_OFCI_BOOTPATH");
	return (e && e[0]) ? e : NULL;
#else
	return g_config.ofci_bootpath[0] ? g_config.ofci_bootpath : NULL;
#endif
}

const char *MachineDiskIsoPathRaw(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	const char *e = std::getenv("NS_M18_DISK_ISO");
	return (e && e[0]) ? e : NULL;
#else
	return g_config.disk_iso_path[0] ? g_config.disk_iso_path : NULL;
#endif
}

bool MachineUsesMMIOBus(void) { return g_config.uses_mmio_bus; }

static const char *lookup_env(const MachineConfigInputs &inputs, const char *name)
{
	return inputs.env_lookup ? inputs.env_lookup(name, inputs.env_opaque) : NULL;
}

static bool input_flag(const MachineConfigInputs &inputs, const char *name)
{
	const char *value = lookup_env(inputs, name);
	return value != NULL && *value != '\0' && strcmp(value, "0") != 0;
}

MachineConfig MachineConfigResolve(const MachineConfigInputs &inputs,
                                   const char **warning)
{
	MachineConfig config = {};
	config.profile = MACHINE_PARAVIRTUAL;
	config.form_factor = MACHINE_FORM_DESKTOP;
	config.capability = MACHINE_CAPABILITY_FAITHFUL;
	config.sheepstation_display_accel = MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF;
	config.profile = MachineProfileParse(
	        inputs.machine_pref, lookup_env(inputs, "NS_MACHINE"),
	        input_flag(inputs, "NS_NW_TRAMPOLINE"), warning);
	/* #2851: the system-architecture setting (#2871, ns_architecture.h) names New Classic as
	 * `newclassic`; New Classic IS a machine profile (no NanoKernel, Trampoline or device
	 * models), so that value selects MACHINE_NEWCLASSIC here, whatever the `machine` pref
	 * says. WHY (plain): SiliconSheep and users set one setting, `architecture`, and get the
	 * whole machine it names. Only the exact value `newclassic` (NS_ARCHITECTURE first, then
	 * the pref, the same order ns_architecture_choose uses) does this; coherent/routed and
	 * unknown values leave the profile choice exactly as before. NOT established: that the
	 * launch also supplies New Classic's boot disk (the newclassic-* profiles arm the .Disk
	 * seam); without one the guest has nothing to boot. */
	{
		const char *a = lookup_env(inputs, "NS_ARCHITECTURE");
		if (a == NULL || *a == '\0')
			a = inputs.architecture_pref;
		if (a != NULL && strcmp(a, "newclassic") == 0)
			config.profile = MACHINE_NEWCLASSIC;
	}
	config.uses_mmio_bus = MachineUsesMMIOBusParse(
	        config.profile, lookup_env(inputs, "NS_MMIO_BUS"));
	config.heavy_68k = MachineHeavy68kEnabledForProfile(
	        config.profile, lookup_env(inputs, "NS_M18_HEAVY_68K"),
	        lookup_env(inputs, "NS_M18_LIGHT_68K"));

	for (unsigned i = 0; i < MachineGraduatedGateCount(); i++) {
		if (MachineFrontierGateForProfile(
		        config.profile, lookup_env(inputs, k_graduated_gates[i])))
			config.graduated_gate_bits |= UINT64_C(1) << i;
	}
	// #1858/#1909 dependency, resolved HERE so every reader and the CONFIG-FP fingerprint
	// see the effective value: the $0 hardware word is only safe while ExtFS's unit 62 is
	// backed, because the Shut Down .EDisk walk reads through [$0] for an empty unit and
	// crashed 3/3 with the hardware word there (PR #2062).  Plain terms: a fingerprint
	// that says "on" must mean the rewrite actually runs.
	for (unsigned i = 0; i < MachineGraduatedGateCount(); i++) {
		if (strcmp(k_graduated_gates[i], "NS_LOWMEM_ZERO_CANONICAL") == 0 &&
		    !MachineConfigGraduatedGateEnabled(config, "NS_EXTFS_DISK_UNIT62"))
			config.graduated_gate_bits &= ~(UINT64_C(1) << i);
	}
	config.ati_display_probe = input_flag(inputs, "NS_M18_DEV_ATI");
	config.ati_apertures = config.ati_display_probe &&
	        input_flag(inputs, "NS_M18_ATI_APERTURES");
	config.ati_agp_topology =
	        MachineConfigGraduatedGateEnabled(
	                config, "NS_M18_DISPLAY_DEVICE") &&
	        config.ati_display_probe &&
	        input_flag(inputs, "NS_M18_ATI_AGP_TOPOLOGY");
	config.ati_r100_identity =
	        input_flag(inputs, "NS_EXPERIMENTAL_ATI_R100_IDENTITY");
	config.ati_rage128ps_identity =
	        input_flag(inputs, "NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY");
	const char *form_warning = NULL;
	config.form_factor = MachineFormFactorParse(
	        inputs.machine_form_factor_pref,
	        lookup_env(inputs, "NS_MACHINE_FORM_FACTOR"),
	        config.profile, &form_warning);
	if (warning && *warning == NULL && form_warning != NULL)
		*warning = form_warning;
	const char *cap_warning = NULL;
	config.capability = MachineCapabilityParse(
	        inputs.machine_capability_pref,
	        lookup_env(inputs, "NS_MACHINE_CAPABILITY"),
	        config.profile, &cap_warning);
	// Preserve any earlier first-failure warning on `*warning`; MachineConfigInit
	// still emits `[MACHINE-CAPABILITY] ... source=refused` unconditionally.
	if (warning && *warning == NULL && cap_warning != NULL)
		*warning = cap_warning;
	const char *display_warning = NULL;
	MachineSheepStationDisplayResolve(
	        config.profile,
	        MachineConfigGraduatedGateEnabled(config, "NS_M18_DISPLAY_DEVICE"),
	        config.ati_display_probe,
	        lookup_env(inputs, "NS_SHEEPSTATION_DISPLAY"),
	        lookup_env(inputs, "NS_SHEEPSTATION_DISPLAY_ACCEL"),
	        &config.sheepstation_display,
	        &config.sheepstation_display_accel,
	        &display_warning);
	if (warning && *warning == NULL && display_warning != NULL)
		*warning = display_warning;
	config.dev_ata = MachineNonZeroChar0(lookup_env(inputs, "NS_M18_DEV_ATA"));
	config.dev_atapi = MachineNonZeroChar0(lookup_env(inputs, "NS_M18_DEV_ATAPI"));
	config.ata_per_device_intrq = MachineBinary01PolicyParse(
	    lookup_env(inputs, "NS_M18_ATA_PER_DEVICE_INTRQ"), true, true);
	config.ata_power_cmds = MachineBinary01PolicyParse(
	    lookup_env(inputs, "NS_M18_ATA_POWER_CMDS"), true, true);
	config.atapi_dma = MachineBinary01PolicyParse(
	    lookup_env(inputs, "NS_M18_ATAPI_DMA"), true, false);
	config.ata_disk_dma = MachineBinary01PolicyParse(
	    lookup_env(inputs, "NS_M18_ATA_DISK_DMA"), true, false);
	config.ata_driver_overlay = MachineDriverOverlayParse(
	    lookup_env(inputs, "NS_ATA_DRIVER_OVERLAY"));
	config.atapi_pacing = MachineBinary01PolicyParse(
	    lookup_env(inputs, "NS_ATAPI_PACING"), false, false);
	config.ofci_display = MachineNonZeroString(lookup_env(inputs, "NS_M18_OFCI_DISPLAY"));
	config.display_pci = MachineNonZeroChar0(lookup_env(inputs, "NS_M18_DISPLAY_PCI"));
	config.pci_scan = MachineNonZeroChar0(lookup_env(inputs, "NS_M18_PCI_SCAN"));
	config.ofci_compat_drivers = MachineNonZeroString(lookup_env(inputs, "NS_M18_OFCI_COMPAT_DRIVERS"));
	config.keylargo_ata_parcel = MachineNonZeroChar0(lookup_env(inputs, "NS_M18_KEYLARGO_ATA_PARCEL"));
	config.cofb_parcel = MachineNonZeroChar0(lookup_env(inputs, "NS_M18_COFB_PARCEL"));
	config.ofci_escc_topology = MachineNonZeroString(lookup_env(inputs, "NS_M18_OFCI_ESCC_TOPOLOGY"));
	config.ofci_claim_topdown = MachineNonZeroString(lookup_env(inputs, "NS_M18_OFCI_CLAIM_TOPDOWN"));
	config.disk_bootdev = MachineNonZeroString(lookup_env(inputs, "NS_M18_DISK_BOOTDEV"));
	config.disk_serve = MachineNonZeroString(lookup_env(inputs, "NS_M18_DISK_SERVE"));
	config.ndrv_stage1 = (lookup_env(inputs, "NS_M18_NDRV_STAGE1") != NULL);
	config.ofci_paths = MachineDriverOverlayParse(lookup_env(inputs, "NS_M18_OFCI_PATHS"));
	config.ii_boot_disk_startlib = MachineStartlibParse(lookup_env(inputs, "NS_II_BOOT_DISK_STARTLIB"));
	config.video_inline_escape = MachineLiteralOne(lookup_env(inputs, "NS_VIDEO_INLINE_ESCAPE"));
	MachineCopyEnvString(config.claim_base_raw, sizeof(config.claim_base_raw),
	                     lookup_env(inputs, "NS_M18_CLAIM_BASE"));
	MachineCopyEnvString(config.video_aapl_interrupts, sizeof(config.video_aapl_interrupts),
	                     lookup_env(inputs, "NS_M18_VIDEO_AAPL_INTERRUPTS"));
	MachineCopyEnvString(config.ofci_bootpath, sizeof(config.ofci_bootpath),
	                     lookup_env(inputs, "NS_M18_OFCI_BOOTPATH"));
	MachineCopyEnvString(config.disk_iso_path, sizeof(config.disk_iso_path),
	                     lookup_env(inputs, "NS_M18_DISK_ISO"));
	MachineGuestAgentResolve(lookup_env(inputs, "NS_GUEST_AGENT_ARM"),
	                         lookup_env(inputs, "NS_GUEST_AGENT_NONCE"),
	                         &config.guest_agent_armed,
	                         config.guest_agent_nonce);
	const char *tau_env = lookup_env(inputs, "NS_EXPERIMENTAL_TAU");
	const char *tau_warning = NULL;
	config.experimental_tau = MachineExperimentalTauParse(tau_env, &tau_warning);
	if (warning && *warning == NULL && tau_warning != NULL)
		*warning = tau_warning;
	const char *tau_temp_warning = NULL;
	config.experimental_tau_temp_c = MachineExperimentalTauTempParse(
	    lookup_env(inputs, "NS_EXPERIMENTAL_TAU_TEMP_C"), &tau_temp_warning);
	if (warning && *warning == NULL && tau_temp_warning != NULL)
		*warning = tau_temp_warning;

	const char *core99_warning = NULL;
	config.experimental_core99_g4 = MachineExperimentalCore99G4Parse(
	    lookup_env(inputs, "NS_EXPERIMENTAL_CORE99_G4"),
	    config.profile, config.capability, &core99_warning);
	if (warning && *warning == NULL && core99_warning != NULL)
		*warning = core99_warning;
	// Core99 UniNorth uses the 4th sparse MMIO slot (ATI BAR2 + ATI BAR1 + GMAC
	// already consume 3 of MMIO_MAX_SPARSE=4). Native NVRAM wire also reserves a
	// sparse slot at 0xff004000, so fail closed before DT/MMIO bringup unless
	// MMIO_MAX_SPARSE is raised in a dedicated kpx_cpu/ change.
	if (config.experimental_core99_g4 &&
	    input_flag(inputs, "NS_NVRAM_NATIVE_WIRE")) {
		config.experimental_core99_g4 = false;
		if (warning && *warning == NULL)
			*warning = "NS_EXPERIMENTAL_CORE99_G4 is incompatible with NS_NVRAM_NATIVE_WIRE=1 (MMIO_MAX_SPARSE=4) - forcing off";
	}
	// #329: The stock 9.2.2 Core99 CPU driver polls the MPC7400 TAU sensor
	// (SPRs 1020..1022) with MSR[EE]=0 (#323). Couple TAU automatically when
	// the single-CPU Core99 lab switch is armed and NS_EXPERIMENTAL_TAU was
	// not explicitly specified, so callers do not need two flags while explicit
	// NS_EXPERIMENTAL_TAU=0/off still disables TAU for falsification.
	if (config.experimental_core99_g4 && (tau_env == NULL || *tau_env == '\0'))
		config.experimental_tau = true;

	return config;
}

bool MachineExperimentalCore99G4Parse(const char *env_value,
                                      MachineProfile profile,
                                      MachineCapabilityProfile capability,
                                      const char **warning)
{
	if (warning)
		*warning = NULL;
	if (env_value == NULL || *env_value == '\0')
		return false;
	if (MachineEnvValueIsOff(env_value))
		return false;
	if (strcmp(env_value, "1") != 0) {
		if (warning)
			*warning = "NS_EXPERIMENTAL_CORE99_G4 has an unknown value (expected 0|1|off) - forcing off";
		return false;
	}
	if (profile != MACHINE_NEWWORLD || capability != MACHINE_CAPABILITY_ENHANCED) {
		if (warning)
			*warning = "NS_EXPERIMENTAL_CORE99_G4 requires NewWorld with machine_capability=enhanced - forcing off";
		return false;
	}
	return true;
}

bool MachineExperimentalTauParse(const char *env_value, const char **warning)
{
	if (warning)
		*warning = NULL;
	if (env_value == NULL || *env_value == '\0')
		return false;
	if (strcmp(env_value, "1") == 0)
		return true;
	if (MachineEnvValueIsOff(env_value))
		return false;
	if (warning)
		*warning = "NS_EXPERIMENTAL_TAU has an unknown value (expected 0|1|off) - forcing off";
	return false;
}

uint8_t MachineExperimentalTauTempParse(const char *env_value, const char **warning)
{
	if (warning)
		*warning = NULL;
	if (env_value == NULL || *env_value == '\0')
		return kMachineExperimentalTauDefaultTempC;
	if (env_value[0] < '0' || env_value[0] > '9') {
		if (warning)
			*warning = "NS_EXPERIMENTAL_TAU_TEMP_C has an invalid value (expected 0..127 C) - using default 45";
		return kMachineExperimentalTauDefaultTempC;
	}
	char *end = NULL;
	const unsigned long v = strtoul(env_value, &end, 10);
	if (!end || *end != '\0' || v > kMachineExperimentalTauMaxTempC) {
		if (warning)
			*warning = "NS_EXPERIMENTAL_TAU_TEMP_C has an invalid value (expected 0..127 C) - using default 45";
		return kMachineExperimentalTauDefaultTempC;
	}
	return (uint8_t)v;
}

void MachineGuestAgentResolve(const char *env_arm,
                              const char *env_nonce,
                              bool *out_armed,
                              char out_nonce[33])
{
	if (out_armed)
		*out_armed = false;
	if (out_nonce)
		memset(out_nonce, 0, 33);
	if (!env_arm || strcmp(env_arm, "1") != 0 || !env_nonce)
		return;
	if (strlen(env_nonce) != 32u)
		return;
	for (size_t i = 0; i < 32u; ++i) {
		const char c = env_nonce[i];
		const bool is_hex_lower = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
		if (!is_hex_lower)
			return;
	}
	if (out_nonce) {
		memcpy(out_nonce, env_nonce, 32u);
		out_nonce[32] = '\0';
	}
	if (out_armed)
		*out_armed = true;
}

#ifndef MACHINE_PROFILE_STANDALONE_TEST
static const char *process_env_lookup(const char *name, void *)
{
	return getenv(name);
}

static bool g_tau_auto_coupled_by_core99 = false;

void MachineConfigInit(void)
{
	if (g_config_initialized)
		return;
	const char *warning = NULL;
	MachineConfigInputs inputs = {
		PrefsFindString("machine"), process_env_lookup, NULL,
		PrefsFindString("architecture"), PrefsFindString("machine_form_factor"),
		PrefsFindString("machine_capability")
	};
	g_config = MachineConfigResolve(inputs, &warning);
	const char *tau_env = getenv("NS_EXPERIMENTAL_TAU");
	g_tau_auto_coupled_by_core99 =
	    g_config.experimental_core99_g4 && (tau_env == NULL || *tau_env == '\0');
	g_config_initialized = true;
	ns_guest_settings_set_machine_capability_enhanced(MachineCapabilityIsEnhanced() ? 1 : 0);
	if (warning)
		fprintf(stderr, "[MACHINE] WARNING: %s\n", warning);
	fprintf(stderr, "[MACHINE] profile=%s mmio_bus=%s\n",
	        MachineProfileName(g_config.profile),
	        g_config.uses_mmio_bus ? "yes" : "no");
	{
		const char *ce = getenv("NS_MACHINE_CAPABILITY");
		const char *cp = PrefsFindString("machine_capability");
		const char *cap_warn = NULL;
		(void)MachineCapabilityParse(cp, ce, g_config.profile, &cap_warn);
		const char *csrc = cap_warn ? "refused"
		                 : (ce && *ce) ? "env"
		                 : (cp && *cp) ? "pref"
		                 : "default";
		fprintf(stderr, "[MACHINE-CAPABILITY] capability=%s profile=%s source=%s\n",
		        MachineCapabilityName(g_config.capability),
		        MachineProfileName(g_config.profile),
		        csrc);
	}
	if (g_config.profile == MACHINE_NEWWORLD) {
		const char *fe = getenv("NS_MACHINE_FORM_FACTOR");
		const char *fp = PrefsFindString("machine_form_factor");
		const char *fsrc = (fe && *fe) ? "env" : (fp && *fp) ? "pref" : "default";
		const bool laptop = (g_config.form_factor == MACHINE_FORM_LAPTOP);
		fprintf(stderr, "[MACHINE-FORM] form_factor=%s model=%s via=%s source=%s\n",
		        MachineFormFactorName(g_config.form_factor),
		        laptop ? "PowerBook3,2" : "PowerMac3,1",
		        laptop ? "pmu" : "cuda",
		        fsrc);
	}
	if (g_config.profile == MACHINE_NEWCLASSIC) {
		/* #2851: New Classic owns its [ARCHITECTURE] receipt (main_unix.cpp's finalize is
		 * NewWorld-only). source names which setting selected it. */
		const char *ae = getenv("NS_ARCHITECTURE"), *ap = PrefsFindString("architecture");
		const char *src = (ae && !strcmp(ae, "newclassic")) ? "env"
		                : (!(ae && *ae) && ap && !strcmp(ap, "newclassic")) ? "pref" : "machine";
		fprintf(stderr, "[ARCHITECTURE] architecture=newclassic source=%s -- New Classic "
		        "(experimental, #2851): host PseudoKernel, no NanoKernel; coherent/routed memory "
		        "do not apply\n", src);
	}
	if (g_config.profile == MACHINE_NEWCLASSIC)
		fprintf(stderr, "[MACHINE] newclassic (New Classic, experimental, #2851): no NanoKernel, "
		        "host PseudoKernel serves the emulator trap table and sc; "
		        "sealed cutover bypassed; ignoresegv FORCED OFF (pref=%s)\n",
		        PrefsFindBool("ignoresegv") ? "true" : "false");
	// HEAVY is the DEFAULT trajectory for NewWorld; LIGHT is a forge dead-end held only as an A/B
	// contingency. The frontier gates read their default via MachineFrontierGate() (no env mutation).
	if (g_config.profile == MACHINE_NEWWORLD)
		fprintf(stderr, "[MACHINE] NewWorld: HEAVY/LLE frontier DEFAULT-ON "
		        "(per-gate NS_M18_<gate>=0 for A/B; NS_M18_HEAVY_68K=0 = the LIGHT contingency)\n");
	if (g_config.sheepstation_display ||
	    g_config.sheepstation_display_accel != MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF)
		fprintf(stderr, "[SHEEPSTATION-DISPLAY] policy latched: identity=%s accel=%s "
		        "(ati_probe=0)\n",
		        g_config.sheepstation_display ? "SheepStation,Display" : "standard",
		        MachineSheepStationDisplayAccelName(g_config.sheepstation_display_accel));
	if (g_config.experimental_tau)
		fprintf(stderr, "[TAU] experimental MPC7400 TAU enabled (synthetic temp=%uC)\n",
		        (unsigned)g_config.experimental_tau_temp_c);
	if (g_config.experimental_core99_g4)
		fprintf(stderr, "[CORE99-G4] single-CPU Core99 G4 lab topology armed "
		        "(profile=%s capability=%s uni-n=0xf8000000 gpio=0xf3000050 tau=%s)\n",
		        MachineProfileName(g_config.profile),
		        MachineCapabilityName(g_config.capability),
		        g_config.experimental_tau ? "on" : "off");
}
#endif

const MachineConfig &CurrentMachineConfig(void)
{
	return g_config;
}

MachineProfile CurrentMachineProfile(void)
{
	return g_config.profile;
}

bool MachineProfileIsNewWorld(void)
{
	return g_config.profile == MACHINE_NEWWORLD;
}

bool MachineProfileIsNewClassic(void)
{
	return g_config.profile == MACHINE_NEWCLASSIC;
}

MachineFormFactor CurrentMachineFormFactor(void)
{
	return g_config.form_factor;
}

bool MachineIsLaptop(void)
{
	return g_config.profile == MACHINE_NEWWORLD &&
	       g_config.form_factor == MACHINE_FORM_LAPTOP;
}

MachineCapabilityProfile CurrentMachineCapability(void)
{
	return g_config.capability;
}

bool MachineCapabilityIsEnhanced(void)
{
	return g_config.profile == MACHINE_NEWWORLD &&
	       g_config.capability == MACHINE_CAPABILITY_ENHANCED;
}

bool MachineGuestAgentArmed(void)
{
	return g_config.guest_agent_armed && g_config.guest_agent_nonce[0] != '\0';
}

const char *MachineGuestAgentNonce(void)
{
	return g_config.guest_agent_nonce;
}

bool MachineExperimentalTauEnabled(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	if (MachineExperimentalTauParse(getenv("NS_EXPERIMENTAL_TAU"), NULL))
		return true;
	const char *tau_env = getenv("NS_EXPERIMENTAL_TAU");
	return (tau_env == NULL || *tau_env == '\0') &&
	       MachineExperimentalCore99G4Enabled();
#else
	// ss_snapshot_prepare_restore_early() runs before PrefsInit()/MachineConfigInit().
	// Once MachineConfigInit() completes, return the resolved immutable config.
	if (g_config_initialized)
		return g_config.experimental_tau;
	if (MachineExperimentalTauParse(getenv("NS_EXPERIMENTAL_TAU"), NULL))
		return true;
	const char *tau_env = getenv("NS_EXPERIMENTAL_TAU");
	return (tau_env == NULL || *tau_env == '\0') &&
	       MachineExperimentalCore99G4Enabled();
#endif
}

bool MachineExperimentalCore99G4Enabled(void)
{
#ifndef MACHINE_PROFILE_STANDALONE_TEST
	if (g_config_initialized)
		return g_config.experimental_core99_g4;
#endif
	// Standalone fixtures and pre-PrefsInit snapshot restore checks evaluate
	// environment inputs through the exact same double-gating contract.
	if (MachineEnvFlag("NS_NVRAM_NATIVE_WIRE"))
		return false;
	const char *arch = getenv("NS_ARCHITECTURE");
	const char *ignored_warning = NULL;
	MachineProfile prof = MachineProfileParse(
	    NULL, getenv("NS_MACHINE"),
	    MachineEnvFlag("NS_NW_TRAMPOLINE"), &ignored_warning);
	if (arch != NULL && strcmp(arch, "newclassic") == 0)
		prof = MACHINE_NEWCLASSIC;
	const MachineCapabilityProfile cap = MachineCapabilityParse(
	    NULL, getenv("NS_MACHINE_CAPABILITY"), prof, NULL);
	return MachineExperimentalCore99G4Parse(
	    getenv("NS_EXPERIMENTAL_CORE99_G4"), prof, cap, NULL);
}

void MachineConfigForceDisableCore99G4(const char *reason)
{
#ifndef MACHINE_PROFILE_STANDALONE_TEST
	if (!g_config_initialized || !g_config.experimental_core99_g4)
		return;
	g_config.experimental_core99_g4 = false;
	if (g_tau_auto_coupled_by_core99) {
		g_config.experimental_tau = false;
		g_tau_auto_coupled_by_core99 = false;
	}
	fprintf(stderr, "[MACHINE] WARNING: NS_EXPERIMENTAL_CORE99_G4 is incompatible with %s - forcing off\n",
	        reason ? reason : "current configuration");
#else
	(void)reason;
#endif
}

uint8_t MachineExperimentalTauTempC(void)
{
#ifdef MACHINE_PROFILE_STANDALONE_TEST
	return MachineExperimentalTauTempParse(getenv("NS_EXPERIMENTAL_TAU_TEMP_C"), NULL);
#else
	if (g_config_initialized)
		return g_config.experimental_tau_temp_c;
	return MachineExperimentalTauTempParse(getenv("NS_EXPERIMENTAL_TAU_TEMP_C"), NULL);
#endif
}
