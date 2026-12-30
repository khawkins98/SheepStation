/*
 *  machine_profile.h - Machine Layer profile selection (MACHINE-LAYER-PLAN.md M0)
 *
 *  Two machine profiles:
 *    MACHINE_PARAVIRTUAL - today's proven path (ROM patches + HLE shims). Default.
 *    MACHINE_NEWWORLD    - the Core99-class fidelity profile (MMIO bus, device
 *                          models, supervisor environment), grown milestone by
 *                          milestone. Selecting it disables the legacy PC-keyed
 *                          serial-skip hacks and the ignoresegv blanket skip.
 *
 *  Precedence: NS_MACHINE env > "machine" pref > legacy NS_NW_TRAMPOLINE env
 *  (deprecated alias for newworld) > default paravirtual. Unknown values warn
 *  and fall through; selection never aborts.
 *
 *  The pref must outrank the alias (#481) because ss-slot-boot.sh presets the
 *  alias. Reversing them makes an explicit OldWorld profile run NewWorld.
 *  Keep this contract in step with MachineProfileParse().
 */

#ifndef MACHINE_PROFILE_H
#define MACHINE_PROFILE_H

#include <stdint.h>

enum MachineProfile {
	MACHINE_PARAVIRTUAL = 0,
	MACHINE_NEWWORLD    = 1,
	/* New Classic (#2851, "machine newclassic"; experimental, opt-in). The
	 * retail v02.28 ROM's 68k emulator runs with NO NanoKernel: the host builds
	 * the kernel data and serves the emulator's KCall trap table and `sc`
	 * (Apple Classic's PseudoKernel shape; machine/pseudo_kernel.cpp).
	 * IsNewWorld() is false, so no Trampoline, OF or device model runs. Nothing
	 * it measures is evidence about the paravirtual or newworld profiles. */
	MACHINE_NEWCLASSIC = 2
};

enum MachineFormFactor {
	MACHINE_FORM_DESKTOP = 0,
	MACHINE_FORM_LAPTOP  = 1
};

enum MachineCapabilityProfile {
	MACHINE_CAPABILITY_FAITHFUL = 0,
	MACHINE_CAPABILITY_ENHANCED = 1
};

enum MachineSheepStationDisplayAccel {
	MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF   = 0,
	MACHINE_SHEEPSTATION_DISPLAY_ACCEL_PROBE = 1,
	MACHINE_SHEEPSTATION_DISPLAY_ACCEL_ON    = 2
};

// Immutable machine-policy snapshot. Diagnostic observers are deliberately
// absent: they may control capture, but they must not become inputs to guest-
// visible machine construction. The bitset covers the reviewed graduated-gate
// catalog exposed below; named accessors keep callers independent of its shape.
enum MachineSwitchSource {
	MACHINE_SWITCH_DEFAULT = 0,
	MACHINE_SWITCH_ON_ENV  = 1,
	MACHINE_SWITCH_OFF_ENV = 2,
	MACHINE_SWITCH_REFUSED = 3
};

struct MachineSwitchPolicy {
	bool enabled;
	MachineSwitchSource source;
	char raw_value[32];
};

struct MachineConfig {
	MachineProfile profile;
	uint64_t graduated_gate_bits;
	bool uses_mmio_bus;
	bool heavy_68k;
	bool ati_display_probe;
	bool ati_apertures;
	bool ati_agp_topology;
	bool ati_r100_identity;
	bool ati_rage128ps_identity;
	MachineFormFactor form_factor;
	MachineCapabilityProfile capability;
	bool sheepstation_display;
	MachineSheepStationDisplayAccel sheepstation_display_accel;
	bool dev_ata;
	bool dev_atapi;
	MachineSwitchPolicy ata_per_device_intrq;
	MachineSwitchPolicy ata_power_cmds;
	MachineSwitchPolicy atapi_dma;
	MachineSwitchPolicy ata_disk_dma;
	bool ata_driver_overlay;
	MachineSwitchPolicy atapi_pacing;
	bool ofci_display;
	bool display_pci;
	bool pci_scan;
	bool ofci_compat_drivers;
	bool keylargo_ata_parcel;
	bool cofb_parcel;
	bool ofci_escc_topology;
	bool ofci_claim_topdown;
	bool disk_bootdev;
	bool disk_serve;
	bool ndrv_stage1;
	bool ofci_paths;
	bool ii_boot_disk_startlib;
	bool video_inline_escape;
	char claim_base_raw[32];
	char video_aapl_interrupts[32];
	char ofci_bootpath[256];
	char disk_iso_path[1024];
	bool guest_agent_armed;
	char guest_agent_nonce[33];
	// Default-off #323 experimental MPC7400 Thermal Assist Unit (TAU) switch
	// and controlled synthetic junction temperature (0..127 C, default 45 C).
	bool experimental_tau;
	uint8_t experimental_tau_temp_c;
	// Default-off #329 single-CPU Core99 G4 lab topology switch. Strictly
	// gated on profile == MACHINE_NEWWORLD && capability == MACHINE_CAPABILITY_ENHANCED.
	bool experimental_core99_g4;
};

// Pure helpers + latched accessors for ATA/ATAPI and OF-CI config switches.
extern MachineSwitchPolicy MachineAtaPerDeviceIntrqPolicy(void);
extern MachineSwitchPolicy MachineAtaPowerCmdsPolicy(void);
extern MachineSwitchPolicy MachineAtapiDmaPolicy(void);
extern MachineSwitchPolicy MachineAtaDiskDmaPolicy(void);
extern MachineSwitchPolicy MachineAtapiPacingPolicy(void);
extern bool MachineDevAtaEnabled(void);
extern bool MachineDevAtapiEnabled(void);
extern bool MachineAtapiDmaEnabled(void);
extern bool MachineAtaDiskDmaEnabled(void);
extern bool MachineAtaDriverOverlayEnabled(void);
extern bool MachineAtapiPacingEnabled(void);
extern bool MachineOfciDisplayEnabled(void);
extern bool MachineDisplayPciEnabled(void);
extern bool MachinePciScanEnabled(void);
extern bool MachineOfciCompatDriversEnabled(void);
extern bool MachineKeylargoAtaParcelEnabled(void);
extern bool MachineCofbParcelEnabled(void);
extern bool MachineOfciEsccTopologyEnabled(void);
extern bool MachineOfciClaimTopdownEnabled(void);
extern bool MachineDiskBootdevEnabled(void);
extern bool MachineDiskServeEnabled(void);
extern bool MachineNdrvStage1Enabled(void);
extern bool MachineOfciPathsEnabled(void);
extern bool MachineIiBootDiskStartlibEnabled(void);
extern bool MachineVideoInlineEscapeEnabled(void);
extern const char *MachineClaimBaseRaw(void);
extern const char *MachineVideoAaplInterruptsRaw(void);
extern const char *MachineOfciBootpathRaw(void);
extern const char *MachineDiskIsoPathRaw(void);

typedef const char *(*MachineConfigEnvLookup)(const char *name, void *opaque);

struct MachineConfigInputs {
	const char *machine_pref;
	MachineConfigEnvLookup env_lookup;
	void *env_opaque;
	/* #2851: the `architecture` pref (NULL = unset). With NS_ARCHITECTURE it can name
	 * `newclassic`, which selects MACHINE_NEWCLASSIC (see MachineConfigResolve). Last so
	 * existing three-field initialisers leave it NULL. */
	const char *architecture_pref;
	/* Issue #10: `machine_form_factor` pref (`desktop` | `laptop`; NULL = unset/desktop). */
	const char *machine_form_factor_pref;
	/* Issue #328: `machine_capability` pref (`faithful` | `enhanced`; NULL = unset/faithful). */
	const char *machine_capability_pref;
};

// Pure decision function (unit-tested standalone; no emulator dependencies).
// pref / env_machine may be NULL (the "machine" pref is registered in Task 2
// with default "paravirtual"). legacy_nw_trampoline = NS_NW_TRAMPOLINE set.
// warning must not be NULL: on deprecated/unknown input, *warning receives a
// static message (else NULL).
extern MachineProfile MachineProfileParse(const char *pref,
                                          const char *env_machine,
                                          bool legacy_nw_trampoline,
                                          const char **warning);

// Pure resolver used by the boot initializer and standalone tests. Environment
// values are borrowed only for the duration of this call.
extern MachineConfig MachineConfigResolve(const MachineConfigInputs &inputs,
                                          const char **warning);
extern bool MachineConfigGraduatedGateEnabled(const MachineConfig &config,
                                              const char *name);

// Process-wide state. Resolve once, immediately after PrefsInit(), before ROM,
// firmware, CPU, or device construction can consult machine policy.
extern void MachineConfigInit(void);
extern const MachineConfig &CurrentMachineConfig(void);
extern MachineProfile CurrentMachineProfile(void);
extern bool MachineProfileIsNewWorld(void);
// #2847 PK-0: true only for "machine newclassic". Every behaviour keyed on it
// prints a receipt; it never widens to paravirtual or newworld.
extern bool MachineProfileIsNewClassic(void);
extern const char *MachineProfileName(MachineProfile profile);

// PowerBook / Desktop form factor (Issue #10). Pure parser + process accessors.
// Laptop mode (via-pmu + PowerBook OF profile) applies only to MACHINE_NEWWORLD;
// non-NewWorld profiles force desktop.
extern MachineFormFactor MachineFormFactorParse(const char *pref,
                                                const char *env_form_factor,
                                                MachineProfile profile,
                                                const char **warning);
extern const char *MachineFormFactorName(MachineFormFactor form_factor);
extern MachineFormFactor CurrentMachineFormFactor(void);
extern bool MachineIsLaptop(void);

// Per-Mac capability profile (Issue #328). Pure parser + process accessors.
// Default is faithful; enhanced is permitted only on MACHINE_NEWWORLD,
// independent of machine_form_factor, and exposes no Core99/CPU experiments or
// host permission lanes.
extern MachineCapabilityProfile MachineCapabilityParse(const char *pref,
                                                       const char *env_capability,
                                                       MachineProfile profile,
                                                       const char **warning);
extern const char *MachineCapabilityName(MachineCapabilityProfile capability);
extern MachineCapabilityProfile CurrentMachineCapability(void);
extern bool MachineCapabilityIsEnhanced(void);

// Centralized diagnostic env flags (NS_NW_MODEL, NS_NW_SYNTH_ENTRY, ...):
// true iff the variable is set, non-empty, and not "0".
/* The shared off spellings for default-on switches: 0, off, false, no (any case). */
extern bool MachineEnvValueIsOff(const char *value);
extern bool MachineEnvFlag(const char *name);

// Pure form of MachineFrontierGate for unit tests and configuration consumers
// that already hold a parsed profile. An explicit value wins; otherwise only
// NewWorld defaults the graduated gate on.
extern bool MachineFrontierGateForProfile(MachineProfile profile,
                                          const char *env_value);

// A reviewed NewWorld-default frontier gate: explicit env wins (incl. "0" = off);
// otherwise it defaults ON for the NewWorld profile and remains OFF for paravirtual.
// Use only after a gate has graduated through the flip-last acceptance process; explicit
// opt-out preserves its A/B control. NS_M18_HEAVY_68K=0 remains the LIGHT contingency.
extern bool MachineFrontierGate(const char *name);

// Reviewed selectors whose absent value means "enabled for NewWorld".  This
// catalog is the inventory used by CONFIG-FP and the offline source audit; add
// a selector here only after its default-on graduation is accepted.  Every
// production reader of a catalogued name must resolve through
// MachineFrontierGate (or a named accessor built on it), never raw getenv.
extern unsigned MachineGraduatedGateCount(void);
extern const char *MachineGraduatedGateName(unsigned index);
extern bool MachineGraduatedGateKnown(const char *name);

// The graduated NewWorld HEAVY/LLE selector. Keep every production consumer
// on this accessor so unset (default-on) and explicit =0 cannot drift apart.
extern bool MachineHeavy68kEnabledForProfile(MachineProfile profile,
                                             const char *heavy_env_value,
                                             const char *legacy_light_env_value);
extern bool MachineHeavy68kEnabled(void);

// Graduated #336 coherent PCI display path. Keep its policy in one accessor so
// OF, ROM patching, MMIO, and the guest-driver bridge cannot drift apart again.
extern bool MachineNativeDisplayEnabled(void);

// Default-off #331 identity probe. This deliberately changes only the identity
// of the already-backed display endpoint; it is not a claim that the current
// Sheep control BAR implements Rage 128 registers.
extern bool MachineAtiDisplayProbeEnabled(void);
// Default-off #331 coherent Rage128 aperture experiment. It is meaningful only
// with the ATI identity, so callers cannot accidentally move the production
// NewSheep display resources by setting this flag alone.
extern bool MachineAtiAperturesEnabled(void);
// Default-off #331 topology discriminator. This is stronger than the ATI
// identity gate: endpoint, config mechanism, and interrupt route move together.
extern bool MachineAtiAgpTopologyEnabled(void);

// Default-off ATI identity treatments are machine policy, not observers. They
// are latched with the rest of the display topology so OF, PCI, MMIO, and CPU
// diagnostics cannot observe different identities within one run.
extern bool MachineAtiR100IdentityEnabled(void);
extern bool MachineAtiRage128PsIdentityEnabled(void);

// Default-off SheepStation Display identity (NS_SHEEPSTATION_DISPLAY=1) and
// QuickDraw dispatch probe / bounded 2D acceleration
// (NS_SHEEPSTATION_DISPLAY_ACCEL=off|probe|on).
// Scoped strictly to NewWorld with the native display device enabled, and
// mutually exclusive with MachineAtiDisplayProbeEnabled() so one cold boot
// never mixes ATI and SheepStation Display policies.
extern void MachineSheepStationDisplayResolve(
	MachineProfile profile,
	bool native_display_enabled,
	bool ati_display_probe_enabled,
	const char *env_display,
	const char *env_accel,
	bool *out_display_enabled,
	MachineSheepStationDisplayAccel *out_accel_mode,
	const char **warning);
extern const char *MachineSheepStationDisplayAccelName(
	MachineSheepStationDisplayAccel mode);
extern bool MachineSheepStationDisplayEnabled(void);
extern MachineSheepStationDisplayAccel MachineSheepStationDisplayAccelMode(void);
extern bool MachineSheepStationDisplayAccelProbeEnabled(void);
extern bool MachineSheepStationDisplayAccelEnabled(void);

// Graduated NewWorld-default-on Screamer/AWACS + KeyLargo DBDMA audio engine.
extern bool MachineDevAwacsEnabled(void);

// Authoritative RAM extents for the NewWorld firmware/NanoKernel handoff.
// Physical memory remains the complete mapped bank; usable memory may reserve
// a measured high-memory slice for live NanoKernel allocations.
static const uint32_t NEWWORLD_NK_RESERVE_BYTES = 0x00400000u;
// The boot plan derives its reserve from the exact v02.28 cold-boot allocator
// and captured default bank topology (newworld_nk_layout.h). Its answers remain
// 0x005dd000 at 256 MiB and 0x0083d000 at 512 MiB, independently matched by live
// NK publication. 64/128 MiB use separately captured producer tables and the
// same arithmetic; their live parity/integrity/lifecycle are separate gates.
// The historical 256 MiB answer is also retained for legacy
// consumers; this does not establish v02.28 allocator semantics for other ROMs.
// Unknown tuples keep the fixed fallback. The live [NK-CONSISTENT-TOP] receipt
// still compares the published top with the kernel's own value.
struct NewWorldBootMemoryPlan {
	bool valid;
	bool legacy_logical_alias_required;
	uint32_t capacity;
	uint32_t nk_reserve_bytes;
};
// Pure exact-tuple boot description. Every nondefault plan additionally requires the
// caller to bind exact v02.28/real Trampoline/Coherent/VM-off before execution;
// a valid description alone establishes neither that scope nor guest health.
extern NewWorldBootMemoryPlan NewWorldBootMemoryPlanFor(uint32_t ram_base,
	uint32_t ram_size);
struct NewWorldMemoryBounds {
	uint32_t physical_top;
	uint32_t usable_top;
	uint32_t usable_size;
};
// Pure: the bounds for an explicit reserve (clamped to ram_size).
extern NewWorldMemoryBounds NewWorldMemoryBoundsForReserve(uint32_t ram_base,
                                                           uint32_t ram_size,
                                                           uint32_t reserve_bytes);
// Pure: the reserve for a layout.  nk_consistent selects the measured NK-consistent
// reserve where one exists (see above); otherwise the fixed 4 MiB.
extern uint32_t NewWorldNkReserveBytesFor(uint32_t ram_base, uint32_t ram_size,
                                          bool nk_consistent);
// Process policy: NS_NW_NK_CONSISTENT_TOP (default on; literal 0 = fixed 4 MiB rollback),
// latched on first use with one receipt.
// Every producer of the 68k-visible usable top (main.cpp BootGlobs, both ROM-patch
// paths, the sealed-plan profile, the glue's forge NKSystemInfo) reads this one
// answer, so they cannot disagree within a run.
extern bool NewWorldNkConsistentTopEnabled(void);
extern uint32_t NewWorldNkReserveBytes(uint32_t ram_base, uint32_t ram_size);
// Env-aware wrapper used by the runtime: reserve_nk_memory=false keeps the full top.
extern NewWorldMemoryBounds NewWorldMemoryBoundsFor(uint32_t ram_base,
                                                    uint32_t ram_size,
                                                    bool reserve_nk_memory);

// Core99 exposes two physical DRAM banks around the NanoKernel's 1 MiB
// low-memory hole, while Mac OS consumes one contiguous logical byte range.
// Keep these coordinate systems explicit: treating a physical top as a
// logical size is the #1151 failure mode this contract prevents.
struct NewWorldPhysicalBank {
	uint32_t physical_start;
	uint32_t logical_start;
	uint32_t size;
};

struct NewWorldPhysicalGeometry {
	bool valid;
	uint32_t physical_size;
	uint32_t usable_size;
	uint32_t logical_size;
	uint32_t bank_count;
	NewWorldPhysicalBank banks[2];
	uint32_t nk_hole_start;
	uint32_t nk_hole_size;
	uint32_t nk_reserve_start;
	uint32_t nk_reserve_size;
};

extern NewWorldPhysicalGeometry NewWorldPhysicalGeometryFor(
	uint32_t ram_base, uint32_t ram_size);

// Producer-only research admission. It never supplies a RAM alias or permits
// a boot: the exact v02.28 NK entry must capture the guest's banks and stop.
extern bool NewWorld512ProducerProbeRequested(void);
extern bool NewWorldRamProducerProbeRequested(void);
extern bool NewWorldRamProducerProbeAllowedFor(uint32_t ram_base, uint32_t ram_size);

// #1834's exact, default-off measurement admission. This deliberately lives
// beside (but outside) the production resolver so tests can pin its narrow
// tuple and candidate conversion contract. A true return only describes the
// host alias experiment; it does not make 128 MiB a supported geometry. On a
// false return, `geometry` is left untouched.
extern bool NewWorldExperimental128AliasProbeGeometryFor(
	const char *probe_value, uint32_t ram_base, uint32_t ram_size,
	NewWorldPhysicalGeometry *geometry);

extern bool NewWorldLogicalToPhysical(const NewWorldPhysicalGeometry &geometry,
	uint32_t logical, uint32_t size, uint32_t *physical);
extern bool NewWorldPhysicalToLogical(const NewWorldPhysicalGeometry &geometry,
	uint32_t physical, uint32_t size, uint32_t *logical);

// Validate the guest-authored NKSystemInfo size prefix before exposing it to
// public consumers. These fields are byte counts, not relocated addresses.
// They must describe page-granular nested extents within configured RAM.
extern bool NewWorldSystemInfoPrefixValidFor(uint32_t ram_size,
                                             uint32_t physical_size,
                                             uint32_t usable_size,
                                             uint32_t logical_size);

// Convert the relocated ROM's legacy low-memory RAM tops to byte counts only
// when they match the authoritative NewWorld usable-memory producer. This is
// pure so malformed/already-converted values and multiple RAM sizes can be
// covered without booting a guest.
struct NewWorldLegacyMemorySizes {
	bool valid;
	uint32_t logical_size;
	uint32_t physical_size;
};
extern NewWorldLegacyMemorySizes NewWorldLegacyMemorySizesFor(
        uint32_t ram_base, uint32_t ram_size, bool reserve_nk_memory,
        uint32_t logical_top, uint32_t physical_top);

// True when the MMIO bus + device models are live: the newworld profile, or the
// named third config "paravirtual + bus + devices - serial-skips" (NS_MMIO_BUS=1).
// MACHINE-LAYER-PLAN.md M1 row, consumer (a).
extern bool MachineUsesMMIOBus(void);

// Pure decision function for the above (unit-tested standalone; no emulator deps).
// env_mmio_bus is the value of NS_MMIO_BUS (may be NULL).
extern bool MachineUsesMMIOBusParse(MachineProfile p, const char *env_mmio_bus);

// #159 C2: Cooperative Guest Agent config resolution (default OFF unless
// NS_GUEST_AGENT_ARM=1 and NS_GUEST_AGENT_NONCE is 32 lowercase hex chars).
extern void MachineGuestAgentResolve(const char *env_arm,
                                     const char *env_nonce,
                                     bool *out_armed,
                                     char out_nonce[33]);
extern bool MachineGuestAgentArmed(void);
extern const char *MachineGuestAgentNonce(void);

// Default-off #323 experimental MPC7400 Thermal Assist Unit (TAU).
// kMachineExperimentalTauDefaultTempC is a documented synthetic die temperature
// (not a calibrated hardware reading); NS_EXPERIMENTAL_TAU_TEMP_C overrides it
// within 0..127 C at MachineConfigResolve() / MachineConfigInit() time.
static const uint8_t kMachineExperimentalTauDefaultTempC = 45u;
static const uint8_t kMachineExperimentalTauMaxTempC     = 127u;
extern bool MachineExperimentalTauParse(const char *env_value,
                                        const char **warning);
extern uint8_t MachineExperimentalTauTempParse(const char *env_value,
                                               const char **warning);
extern bool MachineExperimentalTauEnabled(void);
extern uint8_t MachineExperimentalTauTempC(void);

// Default-off #329 single-CPU Core99 G4 lab switch (NS_EXPERIMENTAL_CORE99_G4=1).
// Strictly double-gated under #328: requires profile == MACHINE_NEWWORLD &&
// capability == MACHINE_CAPABILITY_ENHANCED; any other profile or faithful
// capability forces it off with a warning. Establishes only the one-CPU
// Core99 DT/UniNorth/GPIO contract (no CPU 1, no SMP IPIs, no guest patching).
extern bool MachineExperimentalCore99G4Parse(const char *env_value,
                                             MachineProfile profile,
                                             MachineCapabilityProfile capability,
                                             const char **warning);
extern bool MachineExperimentalCore99G4Enabled(void);
extern void MachineConfigForceDisableCore99G4(const char *reason);

// M11: framebuffer aperture state (set by main_unix.cpp at init time).
// ns_m11_fb:        NS_M11_FB=1 gate is active.
// fb_aperture_mapped: real RAM mapped at fb_aperture_base (quiet mode only; false in LOUD mode).
// fb_aperture_base/size describe the complete PCI framebuffer BAR mapping.
// fb_scanout_base is the exact guest address SDL presents; it equals the BAR
// base for the NewSheep display and APER1+0x8000 for the ATI experiment.
extern bool ns_m11_fb;
extern bool fb_aperture_mapped;
extern uint32_t fb_aperture_base;
extern uint32_t fb_aperture_size;
extern uint32_t fb_scanout_base;

#endif // MACHINE_PROFILE_H
