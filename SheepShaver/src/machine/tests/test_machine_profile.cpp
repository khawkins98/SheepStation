/*
 *  test_machine_profile.cpp - standalone unit test for MachineProfileParse /
 *  MachineEnvFlag. Builds without the emulator (MACHINE_PROFILE_STANDALONE_TEST).
 *  Run: make -C SheepShaver/src/machine test
 */

#include <initializer_list>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "machine_profile.h"
#include "ns_sysinfo_prefix.h"
#include "newworld_nk_layout.h"

static int failures = 0;

static const char *test_env_lookup(const char *name, void *)
{
	return getenv(name);
}

#define CHECK(cond) do { \
	if (cond) { printf("PASS: %s\n", #cond); } \
	else      { printf("FAIL: %s (line %d)\n", #cond, __LINE__); failures++; } \
} while (0)

static void test_kernel_layout()
{
	// Independently pinned allocation fields, not expectations computed by this
	// planner. 256/512/768/1024 retain their live kernel captures. 64/128 input
	// banks were captured pre-NK on 2026-11-17; 768/1024 input banks were
	// captured on 2026-12-17 via NS_NW_RAM_PRODUCER_ONLY=1 and verified live.
	const uint32_t records[][9] = {
        {0x04000000u, 0x3ca0u, 0x080000u, 0x09c000u, 0x03f64000u, 0x3c04u, 0x19u, 0x03beb000u, 0x03f7e000u},
        {0x08000000u, 0x7ca0u, 0x100000u, 0x12c000u, 0x07ed4000u, 0x7b74u, 0x21u, 0x07b53000u, 0x07efe000u},
		{0x10000000u, 0xfca0u, 0x200000u, 0x24c000u, 0x0fdb4000u, 0xfa54u, 0x31u, 0x0fa23000u, 0x0fdfe000u},
		{0x20000000u, 0x1fca0u, 0x400000u, 0x48c000u, 0x1fb74000u, 0x1f814u, 0x51u, 0x1f7c3000u, 0x1fbfe000u},
		{0x30000000u, 0x2fca0u, 0x400000u, 0x4cc000u, 0x2fb34000u, 0x2f7d4u, 0x70u, 0x2f764000u, 0x2fbfe000u},
		{0x40000000u, 0x3fca0u, 0x400000u, 0x50c000u, 0x3faf4000u, 0x3f794u, 0x90u, 0x3f704000u, 0x3fbfe000u}
	};
	for (const auto &record : records) {
		const NewWorldNkLayout p = NewWorldV0228QualifiedKernelLayoutFor(record[0]);
		CHECK(p.valid && p.error == NEWWORLD_NK_LAYOUT_READY);
		CHECK(p.physical_bytes == record[0] - 0x4000u);
		CHECK(p.bank_pages == record[1]);
		CHECK(p.htab_bytes == record[2]);
		CHECK(p.reservation_bytes == record[3]);
		CHECK(p.flat_list_base == record[4]);
		CHECK(p.pages_before_priming == record[5]);
		CHECK(p.primed_pages == record[6]);
		CHECK(p.usable_bytes == record[7]);
		CHECK(p.kdp == record[8]);
		CHECK(p.irp == p.kdp - 0xa000u);
		CHECK(p.logical_ceiling == 0x5fffeu && p.spilled_pages == 0);
		CHECK(p.pages_before_priming * 4u <= p.page_list_bytes);
		const NewWorldBootMemoryPlan boot = NewWorldBootMemoryPlanFor(0, record[0]);
		CHECK(boot.valid && boot.nk_reserve_bytes == record[0] - record[7]);
        CHECK(boot.legacy_logical_alias_required == (record[0] == 0x10000000u));
        CHECK(NewWorldRamQualifiedCapacity(record[0]));
	}
    // Literal capture inputs preserve all 26 producer slots. Extending a final
    // bank in a synthetic fixture would not authenticate the actual producer.
    const uint32_t captured[][2] = {
        {0x04000000u, 0x02e7c000u}, {0x08000000u, 0x06e7c000u},
        {0x10000000u, 0x0ee7c000u}, {0x20000000u, 0x1ee7c000u},
        {0x30000000u, 0x2ee7c000u}, {0x40000000u, 0x3ee7c000u}
    };
    for (const auto &capture : captured) {
        const NewWorldNkBank raw[26] = {
            {0, 0x00c00000u}, {0x00e58000u, 0x000a7000u},
            {0x01000000u, 0x00181000u}, {0x01184000u, capture[1]}
        };
        const auto actual_input = NewWorldV0228KernelLayoutFor(capture[0], raw, 26, 0x4000u);
        const auto canonical = NewWorldV0228QualifiedKernelLayoutFor(capture[0]);
        CHECK(actual_input.valid && canonical.valid);
        CHECK(actual_input.physical_bytes == canonical.physical_bytes);
        CHECK(actual_input.bank_pages == canonical.bank_pages);
        CHECK(actual_input.htab_bytes == canonical.htab_bytes);
        CHECK(actual_input.page_list_bytes == canonical.page_list_bytes);
        CHECK(actual_input.reservation_base == canonical.reservation_base);
        CHECK(actual_input.kdp == canonical.kdp && actual_input.irp == canonical.irp);
        CHECK(actual_input.pages_before_priming == canonical.pages_before_priming);
        CHECK(actual_input.primed_pages == canonical.primed_pages);
        CHECK(actual_input.usable_bytes == canonical.usable_bytes);
    }
    // 1280/1536 MiB collide with ROM_BASE (0x50000000) / KERNEL_DATA2_BASE and stay blocked.
    for (uint32_t unsupported : {0u, 0x06000000u, 0x0c000000u, 0x18000000u,
                                 0x28000000u, 0x50000000u, 0x60000000u}) {
        CHECK(!NewWorldRamQualifiedCapacity(unsupported));
        CHECK(!NewWorldBootMemoryPlanFor(0, unsupported).valid);
    }
	CHECK(!NewWorldV0228QualifiedKernelLayoutFor(0x18000000u).valid);
	CHECK(!NewWorldV0228QualifiedKernelLayoutFor(0x50000000u).valid);
	CHECK(!NewWorldBootMemoryPlanFor(0, 0x18000000u).valid);
	CHECK(!NewWorldBootMemoryPlanFor(0, 0x50000000u).valid);

	// Synthetic topology controls: these are not observations of a Trampoline
	// at a new RAM size. An unaligned bank end retains its tail in the flat list.
	const NewWorldNkBank tail[] = {{0, 0x10100000u}};
	const NewWorldNkLayout t = NewWorldV0228KernelLayoutFor(0x10100000u, tail, 1, 0x4000u);
	CHECK(t.valid && t.htab_bytes == 0x400000u);
	CHECK(t.reservation_end == 0x10000000u && t.alignment_tail_bytes == 0x100000u);
	CHECK(t.pages_before_priming == t.bank_pages - (t.reservation_bytes >> 12));
	// The HTAB transition uses ADJUSTED physical size. Raw capacity is already
	// above 256 MiB at both inputs; only the second adjusted size crosses it.
	const NewWorldNkBank at_transition[] = {{0, 0x10004000u}};
	const NewWorldNkBank past_transition[] = {{0, 0x10005000u}};
	const NewWorldNkLayout at = NewWorldV0228KernelLayoutFor(0x10004000u, at_transition, 1, 0x4000u);
	const NewWorldNkLayout past = NewWorldV0228KernelLayoutFor(0x10005000u, past_transition, 1, 0x4000u);
	CHECK(at.valid && at.physical_bytes == 0x10000000u && at.htab_bytes == 0x200000u);
	CHECK(past.valid && past.physical_bytes == 0x10001000u && past.htab_bytes == 0x400000u);
	const NewWorldNkBank upper[] = {{0, 0x40000000u}};
	const NewWorldNkLayout u = NewWorldV0228KernelLayoutFor(0x40000000u, upper, 1, 0x4000u);
	CHECK(u.valid && u.htab_bytes == 0x400000u && u.reservation_bytes == 0x50c000u);
	CHECK(u.pages_before_priming == 0x3faf0u && u.primed_pages == 0x91u && u.usable_bytes == 0x3fa5f000u);
	CHECK(NewWorldV0228QualifiedKernelLayoutFor(0x40000000u).valid);
	CHECK(NewWorldBootMemoryPlanFor(0, 0x40000000u).valid);
	CHECK(!NewWorldV0228QualifiedKernelLayoutFor(0x50000000u).valid);
	CHECK(!NewWorldBootMemoryPlanFor(0, 0x50000000u).valid);
	const NewWorldNkBank backwards[] = {{0, 0x08000000u}, {0x0ff00000u, 0x00100000u}};
	const NewWorldNkLayout b = NewWorldV0228KernelLayoutFor(0x10000000u, backwards, 2, 0x4000u);
	CHECK(b.valid && b.reservation_bank == 0 && b.reservation_end == 0x08000000u);
	const NewWorldNkBank sparse[] = {{0, 0}, {0, 0x10000000u}, {0, 0}};
	const NewWorldNkLayout s = NewWorldV0228KernelLayoutFor(0x10000000u, sparse, 3, 0x4000u);
	CHECK(s.valid && s.physical_bytes == 0x0fffc000u && s.bank_pages == 0xfffcu);
	CHECK(s.reservation_bank == 1);
	const NewWorldNkBank empty[26] = {};
	CHECK(!NewWorldV0228KernelLayoutFor(0x10000000u, empty, 26, 0).valid);

	const NewWorldNkBank no_fit[] = {{0, 0x10000u}};
	CHECK(NewWorldV0228KernelLayoutFor(0x10000000u, no_fit, 1, 0x4000u).error == NEWWORLD_NK_LAYOUT_NO_RESERVATION);
	const NewWorldNkBank no_pages[] = {{0, 0x4000u}, {0x0fdb4000u, 0x24c000u}};
	CHECK(NewWorldV0228KernelLayoutFor(0x10000000u, no_pages, 2, 0x4000u).error == NEWWORLD_NK_LAYOUT_TOO_FEW_PAGES);
	const NewWorldNkBank eighteen_pages[] = {{0, 0x16000u}, {0x0fdb4000u, 0x24c000u}};
	CHECK(NewWorldV0228KernelLayoutFor(0x10000000u, eighteen_pages, 2, 0x4000u).error == NEWWORLD_NK_LAYOUT_TOO_FEW_PAGES);
	const NewWorldNkBank bad[][2] = {
		{{1, 0x1000u}, {0, 0}},
		{{0, 0x1001u}, {0, 0}},
		{{0, 0x10000000u}, {0x1000u, 0x1000u}},
		{{0x10000u, 0x1000u}, {0, 0x1000u}},
		{{0xfffff000u, 0x2000u}, {0, 0}},
		{{0, 0x20001000u}, {0, 0}}
	};
	for (const auto &banks : bad)
		CHECK(!NewWorldV0228KernelLayoutFor(0x10000000u, banks, 2, 0).valid);
	CHECK(!NewWorldV0228KernelLayoutFor(0x10000000u, NULL, 1, 0).valid);
	CHECK(!NewWorldV0228KernelLayoutFor(0x10000000u, sparse, 0, 0).valid);
	CHECK(!NewWorldV0228KernelLayoutFor(0x10000000u, sparse, 27, 0).valid);
	CHECK(!NewWorldV0228KernelLayoutFor(0x40001000u, tail, 1, 0).valid);
	CHECK(!NewWorldV0228KernelLayoutFor(0x10000001u, sparse, 3, 0).valid);
	CHECK(!NewWorldV0228KernelLayoutFor(0x10000000u, no_fit, 1, 1).valid);
	CHECK(!NewWorldV0228KernelLayoutFor(0x10000000u, no_fit, 1, 0x11000u).valid);

	CHECK(!NewWorldNkReconcilePages(0, 1).valid);
	CHECK(!NewWorldNkReconcilePages(18, 1).valid);
	CHECK(NewWorldNkReconcilePages(19, 1).logical == 1);
	CHECK(NewWorldNkReconcilePages(2048, 4096).primed == 18);
	CHECK(NewWorldNkReconcilePages(2049, 4096).primed == 19);
	CHECK(NewWorldNkReconcilePages(4096, 8192).primed == 19);
	CHECK(NewWorldNkReconcilePages(4097, 8192).primed == 20);
	const NewWorldNkPageCounts clamp = NewWorldNkReconcilePages(100, 64);
	CHECK(clamp.valid && clamp.primed == 18 && clamp.logical == 64 && clamp.spilled == 18);
	CHECK(!NewWorldNkReconcilePages(100, 0).valid);
}

int main()
{
	test_kernel_layout();
	const char *warn;

	// Defaults: nothing set -> paravirtual, no warning
	warn = (const char *)1;
	CHECK(MachineProfileParse(NULL, NULL, false, &warn) == MACHINE_PARAVIRTUAL);
	CHECK(warn == NULL);

	// Pref selects
	CHECK(MachineProfileParse("paravirtual", NULL, false, &warn) == MACHINE_PARAVIRTUAL);
	warn = (const char *)1;
	CHECK(MachineProfileParse("newworld", NULL, false, &warn) == MACHINE_NEWWORLD);
	CHECK(warn == NULL);
	// #2847 PK-0: newclassic is a third, explicit-only profile; never NewWorld,
	// and it inherits no NewWorld frontier gate.
	warn = (const char *)1;
	CHECK(MachineProfileParse("newclassic", NULL, false, &warn) == MACHINE_NEWCLASSIC);
	CHECK(warn == NULL);
	CHECK(MachineProfileParse(NULL, "newclassic", false, &warn) == MACHINE_NEWCLASSIC);
	CHECK(strcmp(MachineProfileName(MACHINE_NEWCLASSIC), "newclassic") == 0);
	CHECK(!MachineFrontierGateForProfile(MACHINE_NEWCLASSIC, NULL));

	// Empty pref -> paravirtual, silently (no warning)
	warn = (const char *)1;
	CHECK(MachineProfileParse("", NULL, false, &warn) == MACHINE_PARAVIRTUAL);
	CHECK(warn == NULL);

	// Unknown pref -> paravirtual + warning (never abort)
	CHECK(MachineProfileParse("g3beige", NULL, false, &warn) == MACHINE_PARAVIRTUAL);
	CHECK(warn != NULL);

	// NS_MACHINE env wins over pref
	CHECK(MachineProfileParse("paravirtual", "newworld", false, &warn) == MACHINE_NEWWORLD);
	CHECK(MachineProfileParse("newworld", "paravirtual", false, &warn) == MACHINE_PARAVIRTUAL);

	// Empty NS_MACHINE -> falls through silently (no warning)
	warn = (const char *)1;
	CHECK(MachineProfileParse(NULL, "", false, &warn) == MACHINE_PARAVIRTUAL);
	CHECK(warn == NULL);

	// Unknown env -> fall through to pref + warning
	CHECK(MachineProfileParse("newworld", "bogus", false, &warn) == MACHINE_NEWWORLD);
	CHECK(warn != NULL);

	// Unknown env with no pref -> default + warning
	CHECK(MachineProfileParse(NULL, "bogus", false, &warn) == MACHINE_PARAVIRTUAL);
	CHECK(warn != NULL);

	// Legacy NS_NW_TRAMPOLINE -> newworld + deprecation warning, but ONLY when nothing
	// explicit was stated.
	CHECK(MachineProfileParse(NULL, NULL, true, &warn) == MACHINE_NEWWORLD);
	CHECK(warn != NULL);

	// CONTRACT CHANGED (#481): an explicit `machine` PREF now beats the deprecated
	// NS_NW_TRAMPOLINE alias. This assertion previously demanded the opposite
	// (== MACHINE_NEWWORLD), and that ordering was a live defect, not a preference:
	// ss-slot-boot.sh presets NS_NW_TRAMPOLINE=1 for every boot, so a profile declaring an
	// OldWorld machine silently ran the NEWWORLD machine layer and an OldWorld ROM boot
	// then faulted on NewWorld-only geometry (0x68ff4xxx) inside an atexit dump. A
	// deprecated alias must not override a statement of intent.
	CHECK(MachineProfileParse("paravirtual", NULL, true, &warn) == MACHINE_PARAVIRTUAL);
	// ...and the disagreement must be REPORTED, not resolved silently.
	CHECK(warn != NULL);

	// Explicit NS_MACHINE beats legacy flag
	CHECK(MachineProfileParse(NULL, "paravirtual", true, &warn) == MACHINE_PARAVIRTUAL);

	/* THE WRAPPER'S PRESETS MUST BE REFUSABLE (#486 follow-up).
	 *
	 * ss-slot-boot.sh forces NS_TERM_DUMP, NS_NW_TRAMPOLINE, NS_ROM_LENIENT and
	 * NS_TIME_SCALE on EVERY boot, so `=0` is the only way an operator or profile can
	 * refuse one. Two of them used to be presence-only `getenv()` tests, which made `=0`
	 * indistinguishable from `=1`:
	 *   - NS_ROM_LENIENT=0 silently stayed ON and broke the Mac OS 8.6 boot (#481);
	 *   - NS_NW_TRAMPOLINE=0 silently stayed ON and produced a FALSE NEGATIVE in the very
	 *     bisect hunting that bug -- it was tested, looked innocent, and was wrongly cleared.
	 *
	 * A gate that cannot be turned off is worse than no gate, so pin the contract here:
	 * for a forced preset, "0" MUST mean off. */
	setenv("NS_NW_TRAMPOLINE", "0", 1);
	CHECK(MachineEnvFlag("NS_NW_TRAMPOLINE") == false);
	CHECK(MachineProfileParse(NULL, NULL, MachineEnvFlag("NS_NW_TRAMPOLINE"), &warn)
	      == MACHINE_PARAVIRTUAL);          // "=0" really refuses the NewWorld selection
	setenv("NS_NW_TRAMPOLINE", "1", 1);
	CHECK(MachineEnvFlag("NS_NW_TRAMPOLINE") == true);
	CHECK(MachineProfileParse(NULL, NULL, MachineEnvFlag("NS_NW_TRAMPOLINE"), &warn)
	      == MACHINE_NEWWORLD);             // positive control: "=1" still selects it
	unsetenv("NS_NW_TRAMPOLINE");

	setenv("NS_TERM_DUMP", "0", 1);
	CHECK(MachineEnvFlag("NS_TERM_DUMP") == false);
	setenv("NS_TERM_DUMP", "1", 1);
	CHECK(MachineEnvFlag("NS_TERM_DUMP") == true);
	unsetenv("NS_TERM_DUMP");

	// MachineEnvFlag: set/unset/zero/empty
	setenv("MP_TEST_FLAG", "1", 1);
	CHECK(MachineEnvFlag("MP_TEST_FLAG") == true);
	setenv("MP_TEST_FLAG", "0", 1);
	CHECK(MachineEnvFlag("MP_TEST_FLAG") == false);
	setenv("MP_TEST_FLAG", "", 1);
	CHECK(MachineEnvFlag("MP_TEST_FLAG") == false);
	unsetenv("MP_TEST_FLAG");
	CHECK(MachineEnvFlag("MP_TEST_FLAG") == false);

	// Graduated frontier gates default on only for NewWorld; explicit values win.
	CHECK(MachineFrontierGateForProfile(MACHINE_NEWWORLD, NULL) == true);
	CHECK(MachineFrontierGateForProfile(MACHINE_NEWWORLD, "") == true);
	CHECK(MachineFrontierGateForProfile(MACHINE_NEWWORLD, "0") == false);
	CHECK(MachineFrontierGateForProfile(MACHINE_NEWWORLD, "1") == true);
	CHECK(MachineFrontierGateForProfile(MACHINE_PARAVIRTUAL, NULL) == false);
	CHECK(MachineFrontierGateForProfile(MACHINE_PARAVIRTUAL, "") == false);
	CHECK(MachineFrontierGateForProfile(MACHINE_PARAVIRTUAL, "0") == false);
	CHECK(MachineFrontierGateForProfile(MACHINE_PARAVIRTUAL, "1") == true);
	// One off-spelling set for every default-on switch: 0/off/false/no, any case.
	CHECK(MachineFrontierGateForProfile(MACHINE_NEWWORLD, "off") == false);
	CHECK(MachineFrontierGateForProfile(MACHINE_NEWWORLD, "FALSE") == false);
	CHECK(MachineFrontierGateForProfile(MACHINE_NEWWORLD, "No") == false);
	CHECK(MachineFrontierGateForProfile(MACHINE_NEWWORLD, "on") == true);
	CHECK(MachineFrontierGateForProfile(MACHINE_NEWWORLD, "yes") == true);
	CHECK(MachineEnvValueIsOff(NULL) == false);
	CHECK(MachineEnvValueIsOff("") == false);
	// 40 -> 44: the #1151 four-gate performance chain graduated together
	// (NS_GDM_SPAN_ONCE, NS_IJIT_CACHE, NS_MMIO_SPAN_FAST, NS_MMIO_SPAN_HULL).
	// 44 -> 46: #1858's $0 word and the #1650 unit-62 .Disk it depends on.
	// 46 -> 47: #1166 scalar continuation join now shares graduated policy.
	// 47 -> 48: the supported Ps selection writer needs latched policy too.
	// 48 -> 47: #2871 Phase C retired NS_M18_LOWMEM_COHERENT (shared lowmem is unconditional).
	// 47 -> 48: KeyLargo Screamer/AWACS + DBDMA graduated to NewWorld default-on.
	CHECK(MachineGraduatedGateCount() == 48);
	CHECK(MachineGraduatedGateKnown("NS_RAGE128_MONO_INVERT32") == true);
	CHECK(MachineGraduatedGateKnown("NS_EXTFS_DISK_UNIT62") == true);
	CHECK(MachineGraduatedGateKnown("NS_LOWMEM_ZERO_CANONICAL") == true);
	CHECK(MachineGraduatedGateKnown("NS_IJIT_CACHE") == true);
	CHECK(MachineGraduatedGateKnown("NS_IJIT_JOIN_SCALAR") == true);
	CHECK(MachineGraduatedGateKnown("NS_GDM_SPAN_ONCE") == true);
	CHECK(MachineGraduatedGateKnown("NS_MMIO_SPAN_FAST") == true);
	CHECK(MachineGraduatedGateKnown("NS_MMIO_SPAN_HULL") == true);
	CHECK(MachineGraduatedGateKnown("NS_M18_IDLE_R31_RESTORE") == false); // opt-in intervention control
	CHECK(MachineGraduatedGateKnown("NS_M18_TRAMPOLINE") == true);
	CHECK(MachineGraduatedGateKnown("NS_M18_DEV_AWACS") == true);
	CHECK(MachineGraduatedGateKnown("NS_M18_DEV_USB") == true);
	CHECK(MachineGraduatedGateKnown("NS_M18_USB_HID_MOUSE") == true);
	CHECK(MachineGraduatedGateKnown("NS_M18_NW_DISK_AUTOMOUNT") == true);
	CHECK(MachineGraduatedGateKnown("NS_JIT_MMIO_SITE_BINARY_SEARCH") == true);
	CHECK(MachineGraduatedGateKnown("NS_JIT_MMIO_SITE_DIRECT") == true);
	CHECK(MachineGraduatedGateKnown("NS_NW_PIC") == false); // still opt-in
	CHECK(MachineGraduatedGateName(MachineGraduatedGateCount()) == NULL);
	CHECK(MachineHeavy68kEnabledForProfile(MACHINE_NEWWORLD, NULL, NULL) == true);
	CHECK(MachineHeavy68kEnabledForProfile(MACHINE_NEWWORLD, "", NULL) == true);
	CHECK(MachineHeavy68kEnabledForProfile(MACHINE_NEWWORLD, "0", NULL) == false);
	CHECK(MachineHeavy68kEnabledForProfile(MACHINE_NEWWORLD, "1", NULL) == true);
	CHECK(MachineHeavy68kEnabledForProfile(MACHINE_PARAVIRTUAL, NULL, NULL) == false);
	// The legacy LIGHT=0 force-HEAVY selector wins over an explicit HEAVY=0,
	// but only for NewWorld; every production consumer sees the same resolution.
	CHECK(MachineHeavy68kEnabledForProfile(MACHINE_NEWWORLD, "0", "0") == true);
	CHECK(MachineHeavy68kEnabledForProfile(MACHINE_NEWWORLD, "0", "1") == false);
	CHECK(MachineHeavy68kEnabledForProfile(MACHINE_PARAVIRTUAL, "0", "0") == false);

	// --- Immutable MachineConfig resolution ---
	// The resolver samples all semantic machine selectors together. NewWorld
	// defaults remain unchanged and unrequested ATI treatments stay off.
	unsetenv("NS_MACHINE");
	unsetenv("NS_NW_TRAMPOLINE");
	unsetenv("NS_MMIO_BUS");
	unsetenv("NS_M18_HEAVY_68K");
	unsetenv("NS_M18_LIGHT_68K");
	unsetenv("NS_M18_DISPLAY_DEVICE");
	unsetenv("NS_M18_DEV_ATI");
	unsetenv("NS_M18_ATI_APERTURES");
	unsetenv("NS_M18_ATI_AGP_TOPOLOGY");
	unsetenv("NS_EXPERIMENTAL_ATI_R100_IDENTITY");
	unsetenv("NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY");
	unsetenv("NS_SHEEPSTATION_DISPLAY");
	unsetenv("NS_SHEEPSTATION_DISPLAY_ACCEL");
	unsetenv("NS_RAGE128_MONO_INVERT32");
	MachineConfigInputs config_inputs = {
		"newworld", test_env_lookup, NULL
	};
	warn = (const char *)1;
	MachineConfig config = MachineConfigResolve(config_inputs, &warn);
	CHECK(warn == NULL);
	CHECK(config.profile == MACHINE_NEWWORLD);
	CHECK(config.uses_mmio_bus == true);
	CHECK(config.heavy_68k == true);
	CHECK(MachineConfigGraduatedGateEnabled(
	        config, "NS_M18_DISPLAY_DEVICE") == true);
	CHECK(config.ati_display_probe == false);
	CHECK(config.ati_apertures == false);
	CHECK(config.ati_agp_topology == false);
	CHECK(config.sheepstation_display == false);
	CHECK(config.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
	CHECK(MachineConfigGraduatedGateEnabled(config, "NS_RAGE128_MONO_INVERT32") == true);

	// Exercise the actual latched resolver, not just its profile predicate:
	// an uncatalogued name fails closed even when the pure default is true.
	// Changing the environment after resolution must not change this snapshot.
	setenv("NS_RAGE128_MONO_INVERT32", "0", 1);
	CHECK(MachineConfigGraduatedGateEnabled(config, "NS_RAGE128_MONO_INVERT32") == true);
	const char *mono_off_values[] = { "0", "off", "FALSE", "No" };
	for (unsigned i = 0; i < sizeof(mono_off_values) / sizeof(mono_off_values[0]); ++i) {
		setenv("NS_RAGE128_MONO_INVERT32", mono_off_values[i], 1);
		MachineConfig off_config = MachineConfigResolve(config_inputs, &warn);
		CHECK(MachineConfigGraduatedGateEnabled(off_config, "NS_RAGE128_MONO_INVERT32") == false);
	}
	unsetenv("NS_RAGE128_MONO_INVERT32");
	MachineConfigInputs paravirtual_inputs = { "paravirtual", test_env_lookup, NULL };
	MachineConfig paravirtual_config = MachineConfigResolve(paravirtual_inputs, &warn);
	CHECK(MachineConfigGraduatedGateEnabled(paravirtual_config, "NS_RAGE128_MONO_INVERT32") == false);

	// #2851: the architecture setting's `newclassic` selects the newclassic profile, from the
	// pref or NS_ARCHITECTURE (env first, as ns_architecture_choose); other values change nothing.
	unsetenv("NS_ARCHITECTURE");
	MachineConfigInputs arch_nc = { "newworld", test_env_lookup, NULL, "newclassic" };
	CHECK(MachineConfigResolve(arch_nc, &warn).profile == MACHINE_NEWCLASSIC);
	MachineConfigInputs arch_coh = { "newworld", test_env_lookup, NULL, "coherent" };
	CHECK(MachineConfigResolve(arch_coh, &warn).profile == MACHINE_NEWWORLD);
	setenv("NS_ARCHITECTURE", "routed", 1);
	CHECK(MachineConfigResolve(arch_nc, &warn).profile == MACHINE_NEWWORLD);
	setenv("NS_ARCHITECTURE", "newclassic", 1);
	CHECK(MachineConfigResolve(paravirtual_inputs, &warn).profile == MACHINE_NEWCLASSIC);
	CHECK(MachineConfigResolve(config_inputs, &warn).profile == MACHINE_NEWCLASSIC);
	unsetenv("NS_ARCHITECTURE");
	CHECK(MachineConfigResolve(config_inputs, &warn).profile == MACHINE_NEWWORLD);

	// Explicit values retain their old polarity and dependency closure: ATI
	// apertures require the ATI endpoint, while AGP additionally requires the
	// graduated display device.
	unsetenv("NS_M18_DEV_AWACS");
	config = MachineConfigResolve(config_inputs, &warn);
	CHECK(MachineConfigGraduatedGateEnabled(config, "NS_M18_DEV_AWACS") == true);
	setenv("NS_M18_DEV_AWACS", "0", 1);
	config = MachineConfigResolve(config_inputs, &warn);
	CHECK(MachineConfigGraduatedGateEnabled(config, "NS_M18_DEV_AWACS") == false);
	unsetenv("NS_M18_DEV_AWACS");

	setenv("NS_M18_DISPLAY_DEVICE", "0", 1);
	setenv("NS_M18_DEV_ATI", "1", 1);
	setenv("NS_M18_ATI_APERTURES", "1", 1);
	setenv("NS_M18_ATI_AGP_TOPOLOGY", "1", 1);
	setenv("NS_EXPERIMENTAL_ATI_R100_IDENTITY", "1", 1);
	config = MachineConfigResolve(config_inputs, &warn);
	CHECK(MachineConfigGraduatedGateEnabled(
	        config, "NS_M18_DISPLAY_DEVICE") == false);
	CHECK(config.ati_display_probe == true);
	CHECK(config.ati_apertures == true);
	CHECK(config.ati_agp_topology == false);
	CHECK(config.ati_r100_identity == true);
	CHECK(config.ati_rage128ps_identity == false);
	CHECK(MachineConfigGraduatedGateEnabled(config, "NS_NOT_A_GATE") == false);

	// #1858/#1909: the $0 word resolves on only while unit 62 does, so CONFIG-FP
	// reports the effective value rather than the request.
	CHECK(MachineConfigGraduatedGateEnabled(config, "NS_LOWMEM_ZERO_CANONICAL") == true);
	setenv("NS_EXTFS_DISK_UNIT62", "0", 1);
	config = MachineConfigResolve(config_inputs, &warn);
	CHECK(MachineConfigGraduatedGateEnabled(config, "NS_EXTFS_DISK_UNIT62") == false);
	CHECK(MachineConfigGraduatedGateEnabled(config, "NS_LOWMEM_ZERO_CANONICAL") == false);
	setenv("NS_LOWMEM_ZERO_CANONICAL", "1", 1);
	config = MachineConfigResolve(config_inputs, &warn);
	CHECK(MachineConfigGraduatedGateEnabled(config, "NS_LOWMEM_ZERO_CANONICAL") == false);
	unsetenv("NS_EXTFS_DISK_UNIT62");
	unsetenv("NS_LOWMEM_ZERO_CANONICAL");
	setenv("NS_M18_DISPLAY_DEVICE", "0", 1);
	config = MachineConfigResolve(config_inputs, &warn);

	// The returned value owns booleans, not environment pointers. Later mutation
	// cannot change what this machine instance was configured to construct.
	setenv("NS_M18_DEV_ATI", "0", 1);
	setenv("NS_EXPERIMENTAL_ATI_R100_IDENTITY", "0", 1);
	CHECK(config.ati_display_probe == true);
	CHECK(config.ati_r100_identity == true);

	// Legacy profile and HEAVY precedence are resolved in the same snapshot.
	config_inputs.machine_pref = NULL;
	setenv("NS_NW_TRAMPOLINE", "1", 1);
	setenv("NS_M18_HEAVY_68K", "0", 1);
	setenv("NS_M18_LIGHT_68K", "0", 1);
	config = MachineConfigResolve(config_inputs, &warn);
	CHECK(config.profile == MACHINE_NEWWORLD);
	CHECK(config.heavy_68k == true);
	CHECK(warn != NULL);

	// The named paravirtual+MMIO diagnostic configuration is preserved.
	config_inputs.machine_pref = "paravirtual";
	unsetenv("NS_NW_TRAMPOLINE");
	setenv("NS_MMIO_BUS", "1", 1);
	config = MachineConfigResolve(config_inputs, &warn);
	CHECK(config.profile == MACHINE_PARAVIRTUAL);
	CHECK(config.uses_mmio_bus == true);
	CHECK(MachineConfigGraduatedGateEnabled(config, "NS_M18_DEV_AWACS") == false);

	unsetenv("NS_MMIO_BUS");
	unsetenv("NS_M18_HEAVY_68K");
	unsetenv("NS_M18_LIGHT_68K");
	unsetenv("NS_M18_DISPLAY_DEVICE");
	unsetenv("NS_M18_DEV_ATI");
	unsetenv("NS_M18_ATI_APERTURES");
	unsetenv("NS_M18_ATI_AGP_TOPOLOGY");
	unsetenv("NS_EXPERIMENTAL_ATI_R100_IDENTITY");
	unsetenv("NS_EXPERIMENTAL_ATI_RAGE128PS_IDENTITY");

	// --- MachineUsesMMIOBusParse (pure decision function) ---
	// newworld profile => true, regardless of env
	CHECK(MachineUsesMMIOBusParse(MACHINE_NEWWORLD, NULL)     == true);
	CHECK(MachineUsesMMIOBusParse(MACHINE_NEWWORLD, "0")      == true);
	CHECK(MachineUsesMMIOBusParse(MACHINE_NEWWORLD, "1")      == true);

	// paravirtual + NS_MMIO_BUS=1 (named third config) => true
	CHECK(MachineUsesMMIOBusParse(MACHINE_PARAVIRTUAL, "1")   == true);
	CHECK(MachineUsesMMIOBusParse(MACHINE_PARAVIRTUAL, "yes") == true);

	// paravirtual, no env or "0" => false
	CHECK(MachineUsesMMIOBusParse(MACHINE_PARAVIRTUAL, NULL)  == false);
	CHECK(MachineUsesMMIOBusParse(MACHINE_PARAVIRTUAL, "0")   == false);
	CHECK(MachineUsesMMIOBusParse(MACHINE_PARAVIRTUAL, "")    == false);

	// --- NewWorldMemoryBoundsFor (pure RAM-bound computation) ---
	NewWorldMemoryBounds bounds = NewWorldMemoryBoundsFor(0x10000000u, 0x10000000u, true);
	CHECK(bounds.physical_top == 0x20000000u);
	CHECK(bounds.usable_top == 0x1fc00000u);
	CHECK(bounds.usable_size == 0x0fc00000u);

	bounds = NewWorldMemoryBoundsFor(0x10000000u, 0x08000000u, true);
	CHECK(bounds.physical_top == 0x18000000u);
	CHECK(bounds.usable_top == 0x17c00000u);
	CHECK(bounds.usable_size == 0x07c00000u);

	bounds = NewWorldMemoryBoundsFor(0x10000000u, 0x20000000u, false);
	CHECK(bounds.physical_top == 0x30000000u);
	CHECK(bounds.usable_top == 0x30000000u);
	CHECK(bounds.usable_size == 0x20000000u);

	// Unsupported tiny configurations saturate instead of wrapping below RAMBase.
	bounds = NewWorldMemoryBoundsFor(0x10000000u, 0x00200000u, true);
	CHECK(bounds.physical_top == 0x10200000u);
	CHECK(bounds.usable_top == 0x10000000u);
	CHECK(bounds.usable_size == 0x00000000u);

	// --- #1665 F3: NK-consistent reserve (pure) ---
	CHECK(NewWorldNkReserveBytesFor(0, 0x10000000u, false) == 0x00400000u);
	CHECK(NewWorldNkReserveBytesFor(0, 0x10000000u, true) == 0x005dd000u);
	// Exact source-grounded boot plans only; other bases/sizes retain fallback.
	CHECK(NewWorldNkReserveBytesFor(0x10000000u, 0x10000000u, true) == 0x00400000u);
	CHECK(NewWorldNkReserveBytesFor(0, 0x04000000u, true) == 0x00415000u);
	CHECK(NewWorldNkReserveBytesFor(0, 0x08000000u, true) == 0x004ad000u);
	CHECK(NewWorldNkReserveBytesFor(0, 0x04000000u, false) == 0x00400000u);
	CHECK(NewWorldNkReserveBytesFor(0, 0x08000000u, false) == 0x00400000u);
	CHECK(NewWorldNkReserveBytesFor(0, 0x20000000u, true) == 0x0083d000u);
	CHECK(NewWorldNkReserveBytesFor(0, 0x30000000u, true) == 0x0089c000u);
	CHECK(NewWorldNkReserveBytesFor(0, 0x40000000u, true) == 0x008fc000u);
	const NewWorldBootMemoryPlan boot256 = NewWorldBootMemoryPlanFor(0, 0x10000000u);
	const NewWorldBootMemoryPlan boot512 = NewWorldBootMemoryPlanFor(0, 0x20000000u);
	const NewWorldBootMemoryPlan boot768 = NewWorldBootMemoryPlanFor(0, 0x30000000u);
	const NewWorldBootMemoryPlan boot1024 = NewWorldBootMemoryPlanFor(0, 0x40000000u);
	CHECK(boot256.valid && boot256.legacy_logical_alias_required);
	CHECK(boot512.valid && !boot512.legacy_logical_alias_required);
	CHECK(boot512.capacity == 0x20000000u && boot512.nk_reserve_bytes == 0x0083d000u);
	CHECK(boot768.valid && !boot768.legacy_logical_alias_required);
	CHECK(boot768.capacity == 0x30000000u && boot768.nk_reserve_bytes == 0x0089c000u);
	CHECK(boot1024.valid && !boot1024.legacy_logical_alias_required);
	CHECK(boot1024.capacity == 0x40000000u && boot1024.nk_reserve_bytes == 0x008fc000u);
	CHECK(!NewWorldBootMemoryPlanFor(0, 0x50000000u).valid);
	CHECK(!NewWorldBootMemoryPlanFor(0x10000000u, 0x20000000u).valid);
	bounds = NewWorldMemoryBoundsForReserve(0, boot512.capacity, boot512.nk_reserve_bytes);
	CHECK(bounds.usable_top == 0x1f7c3000u && bounds.physical_top == 0x20000000u);
	bounds = NewWorldMemoryBoundsForReserve(0, 0x10000000u,
		NewWorldNkReserveBytesFor(0, 0x10000000u, true));
	CHECK(bounds.usable_top == 0x0fa23000u);   // = live NK UsableMemorySize (#1665)
	CHECK(bounds.physical_top == 0x10000000u);
	bounds = NewWorldMemoryBoundsForReserve(0, 0x10000000u, NEWWORLD_NK_RESERVE_BYTES);
	CHECK(bounds.usable_top == 0x0fc00000u);   // the fixed-4MiB control

	// --- #1151 Core99 physical-bank/logical-view geometry ---
	unsetenv("NS_NW_RAM512_PRODUCER_ONLY");
	CHECK(!NewWorld512ProducerProbeRequested());
	setenv("NS_NW_RAM512_PRODUCER_ONLY", "yes", 1);
	CHECK(!NewWorld512ProducerProbeRequested());
	setenv("NS_NW_RAM512_PRODUCER_ONLY", "1", 1);
	CHECK(NewWorld512ProducerProbeRequested());
	// The diagnostic flag never changes production geometry admission.
	CHECK(!NewWorldPhysicalGeometryFor(0, 0x20000000u).valid);
	unsetenv("NS_NW_RAM512_PRODUCER_ONLY");
    unsetenv("NS_NW_RAM_PRODUCER_ONLY");
    CHECK(!NewWorldRamProducerProbeRequested());
    setenv("NS_NW_RAM_PRODUCER_ONLY", "yes", 1);
    CHECK(!NewWorldRamProducerProbeRequested());
    setenv("NS_NW_RAM_PRODUCER_ONLY", "1", 1);
    CHECK(NewWorldRamProducerProbeRequested());
    for (uint32_t capacity : {0x04000000u, 0x08000000u, 0x10000000u, 0x20000000u, 0x30000000u, 0x40000000u})
        CHECK(NewWorldRamProducerProbeAllowedFor(0, capacity));
    CHECK(!NewWorldRamProducerProbeAllowedFor(0, 0x50000000u));
    CHECK(!NewWorldRamProducerProbeAllowedFor(0x1000, 0x08000000u));
    CHECK(!NewWorldRamProducerProbeAllowedFor(0, 0x06000000u));
    CHECK(NewWorldBootMemoryPlanFor(0, 0x04000000u).valid);
    CHECK(NewWorldBootMemoryPlanFor(0, 0x08000000u).valid);
    setenv("NS_NW_RAM512_PRODUCER_ONLY", "1", 1);
    CHECK(!NewWorldRamProducerProbeAllowedFor(0, 0x08000000u));
    CHECK(NewWorldRamProducerProbeAllowedFor(0, 0x20000000u));
    unsetenv("NS_NW_RAM_PRODUCER_ONLY");
    CHECK(NewWorldRamProducerProbeRequested());
    CHECK(!NewWorldRamProducerProbeAllowedFor(0, 0x04000000u));
    unsetenv("NS_NW_RAM512_PRODUCER_ONLY");
    CHECK(!NewWorldRamProducerProbeRequested());
	NewWorldPhysicalGeometry geometry = NewWorldPhysicalGeometryFor(0, 0x10000000u);
	CHECK(geometry.valid);
	CHECK(geometry.physical_size == 0x10000000u);
	CHECK(geometry.usable_size == 0x0fc00000u);
	CHECK(geometry.logical_size == 0x0fc00000u);
	CHECK(geometry.bank_count == 2u);
	CHECK(geometry.banks[0].physical_start == 0u);
	CHECK(geometry.banks[0].logical_start == 0u);
	CHECK(geometry.banks[0].size == 0x00f00000u);
	CHECK(geometry.banks[1].physical_start == 0x01000000u);
	CHECK(geometry.banks[1].logical_start == 0x00f00000u);
	CHECK(geometry.banks[1].size == 0x0ed00000u);
	CHECK(geometry.nk_hole_start == 0x00f00000u);
	CHECK(geometry.nk_hole_size == 0x00100000u);
	CHECK(geometry.nk_reserve_start == 0x0fd00000u);
	CHECK(geometry.nk_reserve_size == 0x00300000u);
	uint32_t converted = 0;
	CHECK(NewWorldLogicalToPhysical(geometry, 0x00000000u, 4, &converted) && converted == 0u);
	CHECK(NewWorldLogicalToPhysical(geometry, 0x00effffcu, 4, &converted) && converted == 0x00effffcu);
	CHECK(NewWorldLogicalToPhysical(geometry, 0x00f00000u, 4, &converted) && converted == 0x01000000u);
	CHECK(NewWorldLogicalToPhysical(geometry, 0x0fbffffcu, 4, &converted) && converted == 0x0fcffffcu);
	CHECK(!NewWorldLogicalToPhysical(geometry, 0x0fc00000u, 4, &converted));
	CHECK(!NewWorldLogicalToPhysical(geometry, 0x00effffcu, 8, &converted));
	CHECK(NewWorldPhysicalToLogical(geometry, 0x01000000u, 4, &converted) && converted == 0x00f00000u);
	CHECK(NewWorldPhysicalToLogical(geometry, 0x0fcffffcu, 4, &converted) && converted == 0x0fbffffcu);
	CHECK(!NewWorldPhysicalToLogical(geometry, 0x00f00000u, 4, &converted));
	CHECK(!NewWorldPhysicalToLogical(geometry, 0x0fd00000u, 4, &converted));
	CHECK(!NewWorldPhysicalGeometryFor(0x10000000u, 0x10000000u).valid);
	CHECK(!NewWorldPhysicalGeometryFor(0, 0x08000000u).valid);

	// --- #1834 experimental 128 MiB alias candidate ---
	// This selector is deliberately separate from production geometry. Pin all
	// disabled/mistyped tuples so a future caller cannot widen an experiment by
	// treating any non-empty value, RAM size, or RAM base as admission.
	NewWorldPhysicalGeometry candidate = {};
	candidate.valid = true; // prove failed selections leave output untouched
	candidate.logical_size = 0xcafebabeu;
	CHECK(!NewWorldExperimental128AliasProbeGeometryFor(NULL, 0, 0x08000000u,
	                                                    &candidate));
	CHECK(candidate.valid == true && candidate.logical_size == 0xcafebabeu);
	CHECK(!NewWorldExperimental128AliasProbeGeometryFor("", 0, 0x08000000u,
	                                                    &candidate));
	CHECK(!NewWorldExperimental128AliasProbeGeometryFor("0", 0, 0x08000000u,
	                                                    &candidate));
	CHECK(!NewWorldExperimental128AliasProbeGeometryFor("2", 0, 0x08000000u,
	                                                    &candidate));
	CHECK(!NewWorldExperimental128AliasProbeGeometryFor("01", 0, 0x08000000u,
	                                                    &candidate));
	CHECK(!NewWorldExperimental128AliasProbeGeometryFor("1", 0x00100000u,
	                                                    0x08000000u, &candidate));
	CHECK(!NewWorldExperimental128AliasProbeGeometryFor("1", 0, 0x10000000u,
	                                                    &candidate));
	CHECK(!NewWorldExperimental128AliasProbeGeometryFor("1", 0, 0x08000000u,
	                                                    NULL));
	CHECK(NewWorldExperimental128AliasProbeGeometryFor("1", 0, 0x08000000u,
	                                                   &candidate));
	CHECK(candidate.valid && candidate.physical_size == 0x08000000u);
	CHECK(candidate.usable_size == 0x07c00000u);
	CHECK(candidate.logical_size == 0x07c00000u);
	CHECK(candidate.bank_count == 2u);
	CHECK(candidate.banks[0].physical_start == 0u &&
	      candidate.banks[0].logical_start == 0u &&
	      candidate.banks[0].size == 0x00f00000u);
	CHECK(candidate.banks[1].physical_start == 0x01000000u &&
	      candidate.banks[1].logical_start == 0x00f00000u &&
	      candidate.banks[1].size == 0x06d00000u);
	CHECK(candidate.nk_hole_start == 0x00f00000u &&
	      candidate.nk_hole_size == 0x00100000u);
	CHECK(candidate.nk_reserve_start == 0x07d00000u &&
	      candidate.nk_reserve_size == 0x00300000u);
	// Both conversion directions, every admitted bank edge, the omitted hole
	// and reserve, cross-bank spans, and overflow must stay fail-closed.
	CHECK(NewWorldLogicalToPhysical(candidate, 0u, 4, &converted) && converted == 0u);
	CHECK(NewWorldLogicalToPhysical(candidate, 0x00effffcu, 4, &converted) &&
	      converted == 0x00effffcu);
	CHECK(NewWorldLogicalToPhysical(candidate, 0x00f00000u, 4, &converted) &&
	      converted == 0x01000000u);
	CHECK(NewWorldLogicalToPhysical(candidate, 0x07bffffcu, 4, &converted) &&
	      converted == 0x07cffffcu);
	CHECK(!NewWorldLogicalToPhysical(candidate, 0x07c00000u, 4, &converted));
	CHECK(!NewWorldLogicalToPhysical(candidate, 0x00effffcu, 8, &converted));
	CHECK(!NewWorldLogicalToPhysical(candidate, 0xfffffffcu, 8, &converted));
	CHECK(NewWorldPhysicalToLogical(candidate, 0u, 4, &converted) && converted == 0u);
	CHECK(NewWorldPhysicalToLogical(candidate, 0x00effffcu, 4, &converted) &&
	      converted == 0x00effffcu);
	CHECK(NewWorldPhysicalToLogical(candidate, 0x01000000u, 4, &converted) &&
	      converted == 0x00f00000u);
	CHECK(NewWorldPhysicalToLogical(candidate, 0x07cffffcu, 4, &converted) &&
	      converted == 0x07bffffcu);
	CHECK(!NewWorldPhysicalToLogical(candidate, 0x00f00000u, 4, &converted));
	CHECK(!NewWorldPhysicalToLogical(candidate, 0x07d00000u, 4, &converted));
	CHECK(!NewWorldPhysicalToLogical(candidate, 0x00effffcu, 8, &converted));
	CHECK(!NewWorldPhysicalToLogical(candidate, 0xfffffffcu, 8, &converted));
	CHECK(!NewWorldPhysicalGeometryFor(0, 0x08000000u).valid);

	// --- #397 NKSystemInfo public-prefix validation ---
	CHECK(NewWorldSystemInfoPrefixValidFor(
	        0x10000000u, 0x0fffc000u, 0x0fd7f000u, 0x0fd7f000u) == true);
	CHECK(NewWorldSystemInfoPrefixValidFor(
	        0x08000000u, 0x07ffc000u, 0x07c00000u, 0x07bff000u) == true);
	// Zero/incomplete, out-of-range, ill-ordered, and non-page values fail closed.
	CHECK(NewWorldSystemInfoPrefixValidFor(
	        0x10000000u, 0u, 0x0fd7f000u, 0x0fd7f000u) == false);
	CHECK(NewWorldSystemInfoPrefixValidFor(
	        0x10000000u, 0x10001000u, 0x0fd7f000u, 0x0fd7f000u) == false);
	CHECK(NewWorldSystemInfoPrefixValidFor(
	        0x10000000u, 0x0fd7f000u, 0x0fffc000u, 0x0fd7f000u) == false);
	CHECK(NewWorldSystemInfoPrefixValidFor(
	        0x10000000u, 0x0fffc000u, 0x0fd7f000u, 0x0fe00000u) == false);
	CHECK(NewWorldSystemInfoPrefixValidFor(
	        0x10000000u, 0x0fffc001u, 0x0fd7f000u, 0x0fd7f000u) == false);

	// #397: exercise the production arena repair and bound the copy to the prefix.
	const NsSystemInfoPrefix expected = {0x0fffc000u, 0x0fa23000u, 0x0fa22000u};
	const uint32_t live_words[] = {
		__builtin_bswap32(expected.physical), __builtin_bswap32(expected.usable),
		__builtin_bswap32(expected.logical), 0xffffffffu
	};
	uint32_t arena_words[] = {live_words[0], live_words[1], live_words[2], 0x12345678u};
	CHECK(!NsRepairSystemInfoArenaPrefix(arena_words, expected));
	for (unsigned word = 0; word < 3; ++word) {
		arena_words[word] = 0;
		CHECK(NsRepairSystemInfoArenaPrefix(arena_words, expected));
		CHECK(NsReadSystemInfoArenaPrefix(arena_words) == expected);
		CHECK(arena_words[3] == 0x12345678u);
	}

	// --- #397 relocated-ROM legacy RAM-top conversion ---
	NewWorldLegacyMemorySizes sizes = NewWorldLegacyMemorySizesFor(
	        0x10000000u, 0x08000000u, true, 0x17bfff88u, 0x17c00000u);
	CHECK(sizes.valid == true);
	CHECK(sizes.logical_size == 0x07bfff88u);
	CHECK(sizes.physical_size == 0x07c00000u);

	sizes = NewWorldLegacyMemorySizesFor(
	        0x10000000u, 0x10000000u, true, 0x1fbfff88u, 0x1fc00000u);
	CHECK(sizes.valid == true);
	CHECK(sizes.logical_size == 0x0fbfff88u);
	CHECK(sizes.physical_size == 0x0fc00000u);

	sizes = NewWorldLegacyMemorySizesFor(
	        0x10000000u, 0x20000000u, true, 0x2fbfff88u, 0x2fc00000u);
	CHECK(sizes.valid == true);
	CHECK(sizes.logical_size == 0x1fbfff88u);
	CHECK(sizes.physical_size == 0x1fc00000u);

	// An already-converted carved 512 MiB size is not its absolute top.
	sizes = NewWorldLegacyMemorySizesFor(
	        0x10000000u, 0x20000000u, true, 0x1fbfff88u, 0x1fc00000u);
	CHECK(sizes.valid == false);
	// Ordered but producer-inconsistent/corrupt inputs fail closed.
	sizes = NewWorldLegacyMemorySizesFor(
	        0x10000000u, 0x10000000u, true, 0x1fbfff88u, 0x1fd00000u);
	CHECK(sizes.valid == false);
	sizes = NewWorldLegacyMemorySizesFor(
	        0x10000000u, 0x10000000u, true, 0x1fd00000u, 0x1fc00000u);
	CHECK(sizes.valid == false);
	// Repeating the authentic producer values remains a valid pure conversion.
	sizes = NewWorldLegacyMemorySizesFor(
	        0x10000000u, 0x10000000u, true, 0x1fbfff88u, 0x1fc00000u);
	CHECK(sizes.valid == true);

	// --- Issue #10: MachineFormFactorParse & MachineConfigResolve form_factor ---
	unsetenv("NS_MACHINE_FORM_FACTOR");
	const char *fw = NULL;
	CHECK(MachineFormFactorParse(NULL, NULL, MACHINE_NEWWORLD, &fw) == MACHINE_FORM_DESKTOP && fw == NULL);
	CHECK(MachineFormFactorParse("laptop", NULL, MACHINE_NEWWORLD, &fw) == MACHINE_FORM_LAPTOP && fw == NULL);
	CHECK(MachineFormFactorParse("powerbook", NULL, MACHINE_NEWWORLD, &fw) == MACHINE_FORM_LAPTOP && fw == NULL);
	CHECK(MachineFormFactorParse("laptop", "desktop", MACHINE_NEWWORLD, &fw) == MACHINE_FORM_DESKTOP && fw == NULL);
	CHECK(MachineFormFactorParse("desktop", "laptop", MACHINE_NEWWORLD, &fw) == MACHINE_FORM_LAPTOP && fw == NULL);
	CHECK(MachineFormFactorParse("laptop", NULL, MACHINE_PARAVIRTUAL, &fw) == MACHINE_FORM_DESKTOP && fw != NULL);
	CHECK(MachineFormFactorParse(NULL, "laptop", MACHINE_NEWCLASSIC, &fw) == MACHINE_FORM_DESKTOP && fw != NULL);
	CHECK(MachineFormFactorParse("laptop", "bogus", MACHINE_NEWWORLD, &fw) == MACHINE_FORM_LAPTOP && fw != NULL);
	CHECK(MachineFormFactorParse("bogus", NULL, MACHINE_NEWWORLD, &fw) == MACHINE_FORM_DESKTOP && fw != NULL);
	CHECK(strcmp(MachineFormFactorName(MACHINE_FORM_DESKTOP), "desktop") == 0);
	CHECK(strcmp(MachineFormFactorName(MACHINE_FORM_LAPTOP), "laptop") == 0);

	MachineConfigInputs ff_in = { "newworld", test_env_lookup, NULL, NULL, "laptop" };
	CHECK(MachineConfigResolve(ff_in, &fw).form_factor == MACHINE_FORM_LAPTOP);
	setenv("NS_MACHINE_FORM_FACTOR", "desktop", 1);
	CHECK(MachineConfigResolve(ff_in, &fw).form_factor == MACHINE_FORM_DESKTOP);
	unsetenv("NS_MACHINE_FORM_FACTOR");

	// --- WB-8: bare-MiB ramsize parsing (must not clamp 1024 to 16 MiB) ---
	bool clamped = true;
	CHECK(SheepShaverParseRamSizePref(1024, &clamped) == 0x40000000u && !clamped);
	CHECK(SheepShaverParseRamSizePref(768, &clamped) == 0x30000000u && !clamped);
	CHECK(SheepShaverParseRamSizePref(512, &clamped) == 0x20000000u && !clamped);
	CHECK(SheepShaverParseRamSizePref(1024 * 1024 * 1024, &clamped) == 0x40000000u && !clamped);
	CHECK(SheepShaverParseRamSizePref(16 * 1024 * 1024, &clamped) == 0x01000000u && !clamped);
	CHECK(SheepShaverParseRamSizePref(8, &clamped) == 0x01000000u && clamped);
	CHECK(SheepShaverParseRamSizePref(1024 * 1024, &clamped) == 0x01000000u && clamped);
	CHECK(SheepShaverParseRamSizePref(0, &clamped) == 0x01000000u && clamped);
	CHECK(SheepShaverParseRamSizePref(-1, &clamped) == 0x01000000u && clamped);

	// --- SheepStation Display identity & QuickDraw dispatch probe policy ---
	unsetenv("NS_SHEEPSTATION_DISPLAY");
	unsetenv("NS_SHEEPSTATION_DISPLAY_ACCEL");
	unsetenv("NS_M18_DEV_ATI");
	unsetenv("NS_M18_DISPLAY_DEVICE");
	{
		MachineConfigInputs ss_nw = { "newworld", test_env_lookup, NULL };
		MachineConfigInputs ss_pv = { "paravirtual", test_env_lookup, NULL };
		MachineConfigInputs ss_nc = { "newclassic", test_env_lookup, NULL };
		const char *dw = (const char *)1;

		// Default unset: inert (Standard Display, accel off, no warning).
		MachineConfig c = MachineConfigResolve(ss_nw, &dw);
		CHECK(dw == NULL);
		CHECK(c.sheepstation_display == false);
		CHECK(c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		CHECK(strcmp(MachineSheepStationDisplayAccelName(c.sheepstation_display_accel), "off") == 0);

		// Explicit off spellings stay inert with no warning.
		for (const char *off_val : { "0", "off", "FALSE", "No" }) {
			setenv("NS_SHEEPSTATION_DISPLAY", off_val, 1);
			setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", off_val, 1);
			dw = (const char *)1;
			c = MachineConfigResolve(ss_nw, &dw);
			CHECK(dw == NULL);
			CHECK(c.sheepstation_display == false);
			CHECK(c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		}
		unsetenv("NS_SHEEPSTATION_DISPLAY");
		unsetenv("NS_SHEEPSTATION_DISPLAY_ACCEL");

		// Identity only (NS_SHEEPSTATION_DISPLAY=1, accel unset).
		setenv("NS_SHEEPSTATION_DISPLAY", "1", 1);
		dw = (const char *)1;
		c = MachineConfigResolve(ss_nw, &dw);
		CHECK(dw == NULL);
		CHECK(c.sheepstation_display == true);
		CHECK(c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		CHECK(c.ati_display_probe == false);

		// Identity + probe (NS_SHEEPSTATION_DISPLAY=1, NS_SHEEPSTATION_DISPLAY_ACCEL=probe).
		setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", "PROBE", 1);
		dw = (const char *)1;
		c = MachineConfigResolve(ss_nw, &dw);
		CHECK(dw == NULL);
		CHECK(c.sheepstation_display == true);
		CHECK(c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_PROBE);
		CHECK(strcmp(MachineSheepStationDisplayAccelName(c.sheepstation_display_accel), "probe") == 0);

		// Latched immutability: post-resolve env edits cannot mutate snapshot.
		setenv("NS_SHEEPSTATION_DISPLAY", "0", 1);
		setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", "off", 1);
		CHECK(c.sheepstation_display == true);
		CHECK(c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_PROBE);

		// Probe alone implies SheepStation Display identity (Standard Display stays unprobed).
		unsetenv("NS_SHEEPSTATION_DISPLAY");
		setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", "probe", 1);
		dw = (const char *)1;
		c = MachineConfigResolve(ss_nw, &dw);
		CHECK(dw == NULL);
		CHECK(c.sheepstation_display == true);
		CHECK(c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_PROBE);

		// Explicit NS_SHEEPSTATION_DISPLAY=0|off vetoes ACCEL=probe with a warning.
		for (const char *veto_val : { "0", "off" }) {
			setenv("NS_SHEEPSTATION_DISPLAY", veto_val, 1);
			dw = NULL;
			c = MachineConfigResolve(ss_nw, &dw);
			CHECK(dw != NULL);
			CHECK(c.sheepstation_display == false);
			CHECK(c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		}

		// ACCEL=on|1 implies SheepStation Display identity and enables bounded 2D accel.
		for (const char *on_val : { "on", "ON", "1" }) {
			unsetenv("NS_SHEEPSTATION_DISPLAY");
			setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", on_val, 1);
			dw = (const char *)1;
			c = MachineConfigResolve(ss_nw, &dw);
			CHECK(dw == NULL);
			CHECK(c.sheepstation_display == true);
			CHECK(c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_ON);
			CHECK(strcmp(MachineSheepStationDisplayAccelName(c.sheepstation_display_accel), "on") == 0);
			setenv("NS_M18_DISPLAY_DEVICE", "1", 1);
			CHECK(MachineSheepStationDisplayEnabled() == true);
			CHECK(MachineSheepStationDisplayAccelEnabled() == true);
			CHECK(MachineSheepStationDisplayAccelProbeEnabled() == false);
			unsetenv("NS_M18_DISPLAY_DEVICE");
		}

		// Explicit NS_SHEEPSTATION_DISPLAY=0|off vetoes ACCEL=on so Standard Display stays unaccelerated.
		for (const char *veto_val : { "0", "off", "false", "no" }) {
			setenv("NS_SHEEPSTATION_DISPLAY", veto_val, 1);
			setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", "on", 1);
			dw = NULL;
			c = MachineConfigResolve(ss_nw, &dw);
			CHECK(dw != NULL);
			CHECK(c.sheepstation_display == false);
			CHECK(c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
			setenv("NS_M18_DISPLAY_DEVICE", "1", 1);
			CHECK(MachineSheepStationDisplayEnabled() == false);
			CHECK(MachineSheepStationDisplayAccelEnabled() == false);
			unsetenv("NS_M18_DISPLAY_DEVICE");
		}

		// Mutual exclusion of ACCEL=on with MachineAtiDisplayProbeEnabled() (NS_M18_DEV_ATI=1).
		setenv("NS_SHEEPSTATION_DISPLAY", "1", 1);
		setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", "on", 1);
		setenv("NS_M18_DEV_ATI", "1", 1);
		dw = NULL;
		c = MachineConfigResolve(ss_nw, &dw);
		CHECK(dw != NULL);
		CHECK(c.ati_display_probe == true);
		CHECK(c.sheepstation_display == false);
		CHECK(c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		unsetenv("NS_M18_DEV_ATI");

		// Mutual exclusion with MachineAtiDisplayProbeEnabled() (NS_M18_DEV_ATI=1).
		setenv("NS_SHEEPSTATION_DISPLAY", "1", 1);
		setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", "probe", 1);
		setenv("NS_M18_DEV_ATI", "1", 1);
		dw = NULL;
		c = MachineConfigResolve(ss_nw, &dw);
		CHECK(dw != NULL);
		CHECK(c.ati_display_probe == true);
		CHECK(c.sheepstation_display == false);
		CHECK(c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		unsetenv("NS_M18_DEV_ATI");

		// Non-NewWorld profiles (paravirtual / newclassic) and NS_M18_DISPLAY_DEVICE=0 fail closed.
		dw = NULL;
		c = MachineConfigResolve(ss_pv, &dw);
		CHECK(dw != NULL && !c.sheepstation_display &&
		      c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		dw = NULL;
		c = MachineConfigResolve(ss_nc, &dw);
		CHECK(dw != NULL && !c.sheepstation_display &&
		      c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		setenv("NS_M18_DISPLAY_DEVICE", "0", 1);
		dw = NULL;
		c = MachineConfigResolve(ss_nw, &dw);
		CHECK(dw != NULL && !c.sheepstation_display &&
		      c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		unsetenv("NS_M18_DISPLAY_DEVICE");

		// Unknown values fail closed with a warning (even if ACCEL=probe is also set).
		setenv("NS_SHEEPSTATION_DISPLAY", "bogus", 1);
		unsetenv("NS_SHEEPSTATION_DISPLAY_ACCEL");
		dw = NULL;
		c = MachineConfigResolve(ss_nw, &dw);
		CHECK(dw != NULL && !c.sheepstation_display &&
		      c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		setenv("NS_SHEEPSTATION_DISPLAY", "bogus", 1);
		setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", "probe", 1);
		dw = NULL;
		c = MachineConfigResolve(ss_nw, &dw);
		CHECK(dw != NULL && !c.sheepstation_display &&
		      c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		setenv("NS_SHEEPSTATION_DISPLAY", "1", 1);
		setenv("NS_SHEEPSTATION_DISPLAY_ACCEL", "2d_blit", 1);
		dw = NULL;
		c = MachineConfigResolve(ss_nw, &dw);
		CHECK(dw != NULL && c.sheepstation_display &&
		      c.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);

		unsetenv("NS_SHEEPSTATION_DISPLAY");
		unsetenv("NS_SHEEPSTATION_DISPLAY_ACCEL");
	}

	// --- #98 3B: consolidated ATA / ATAPI / OFCI config in MachineConfigResolve ---
	{
		struct LocalEnv { const char *k; const char *v; };
		auto lookup_list = [](const char *name, void *opaque) -> const char * {
			const LocalEnv *items = (const LocalEnv *)opaque;
			for (int i = 0; items[i].k; ++i)
				if (strcmp(items[i].k, name) == 0)
					return items[i].v;
			return NULL;
		};
		const LocalEnv empty_env[] = { {NULL, NULL} };
		MachineConfigInputs defaults_in = {};
		defaults_in.machine_pref = "newworld";
		defaults_in.env_lookup = lookup_list;
		defaults_in.env_opaque = (void *)empty_env;
		const char *w = NULL;
		MachineConfig def = MachineConfigResolve(defaults_in, &w);
		CHECK(!def.dev_ata && !def.dev_atapi);
		CHECK(def.ata_per_device_intrq.enabled &&
		      def.ata_per_device_intrq.source == MACHINE_SWITCH_DEFAULT);
		CHECK(def.ata_power_cmds.enabled &&
		      def.ata_power_cmds.source == MACHINE_SWITCH_DEFAULT);
		CHECK(def.atapi_dma.enabled &&
		      def.atapi_dma.source == MACHINE_SWITCH_DEFAULT);
		CHECK(def.ata_disk_dma.enabled &&
		      def.ata_disk_dma.source == MACHINE_SWITCH_DEFAULT);
		CHECK(def.ata_driver_overlay == true);
		CHECK(!def.atapi_pacing.enabled &&
		      def.atapi_pacing.source == MACHINE_SWITCH_DEFAULT);
		CHECK(def.ofci_paths == true);
		CHECK(def.ii_boot_disk_startlib == true);
		CHECK(def.video_inline_escape == false);
		CHECK(def.claim_base_raw[0] == '\0');
		CHECK(def.ofci_bootpath[0] == '\0');
		CHECK(def.disk_iso_path[0] == '\0');

		const LocalEnv custom_env[] = {
			{"NS_M18_DEV_ATA", "1"},
			{"NS_M18_DEV_ATAPI", "1"},
			{"NS_M18_ATA_PER_DEVICE_INTRQ", "bogus"},
			{"NS_M18_ATA_POWER_CMDS", "0"},
			{"NS_M18_ATAPI_DMA", "bogus"},
			{"NS_M18_ATA_DISK_DMA", "0"},
			{"NS_ATA_DRIVER_OVERLAY", "0"},
			{"NS_ATAPI_PACING", "1"},
			{"NS_M18_OFCI_PATHS", "0"},
			{"NS_II_BOOT_DISK_STARTLIB", "0"},
			{"NS_VIDEO_INLINE_ESCAPE", "1"},
			{"NS_M18_CLAIM_BASE", "0x02000000"},
			{"NS_M18_OFCI_BOOTPATH", "/pci/mac-io/ata-3/ata-disk@0:6"},
			{"NS_M18_DISK_ISO", "/tmp/test.iso"},
			{NULL, NULL}
		};
		MachineConfigInputs custom_in = {};
		custom_in.machine_pref = "newworld";
		custom_in.env_lookup = lookup_list;
		custom_in.env_opaque = (void *)custom_env;
		MachineConfig c = MachineConfigResolve(custom_in, &w);
		CHECK(c.dev_ata && c.dev_atapi);
		CHECK(c.ata_per_device_intrq.enabled &&
		      c.ata_per_device_intrq.source == MACHINE_SWITCH_REFUSED &&
		      strcmp(c.ata_per_device_intrq.raw_value, "bogus") == 0);
		CHECK(!c.ata_power_cmds.enabled &&
		      c.ata_power_cmds.source == MACHINE_SWITCH_OFF_ENV);
		CHECK(!c.atapi_dma.enabled &&
		      c.atapi_dma.source == MACHINE_SWITCH_REFUSED);
		CHECK(!c.ata_disk_dma.enabled &&
		      c.ata_disk_dma.source == MACHINE_SWITCH_OFF_ENV);
		CHECK(c.ata_driver_overlay == false);
		CHECK(c.atapi_pacing.enabled &&
		      c.atapi_pacing.source == MACHINE_SWITCH_ON_ENV);
		CHECK(c.ofci_paths == false);
		CHECK(c.ii_boot_disk_startlib == false);
		CHECK(c.video_inline_escape == true);
		CHECK(strcmp(c.claim_base_raw, "0x02000000") == 0);
		CHECK(strcmp(c.ofci_bootpath, "/pci/mac-io/ata-3/ata-disk@0:6") == 0);
		CHECK(strcmp(c.disk_iso_path, "/tmp/test.iso") == 0);
		CHECK(!c.guest_agent_armed && c.guest_agent_nonce[0] == '\0');
	}

	// --- #159 C2: Guest Agent arming + 32-hex nonce resolution in MachineConfigResolve ---
	{
		struct LocalEnv { const char *k; const char *v; };
		auto lookup_list = [](const char *name, void *opaque) -> const char * {
			const LocalEnv *items = (const LocalEnv *)opaque;
			for (int i = 0; items[i].k; ++i)
				if (strcmp(items[i].k, name) == 0)
					return items[i].v;
			return NULL;
		};
		const char *w = NULL;
		const LocalEnv valid_env[] = {
			{"NS_GUEST_AGENT_ARM", "1"},
			{"NS_GUEST_AGENT_NONCE", "0123456789abcdef0123456789abcdef"},
			{NULL, NULL}
		};
		MachineConfigInputs in = {};
		in.machine_pref = "newworld";
		in.env_lookup = lookup_list;
		in.env_opaque = (void *)valid_env;
		MachineConfig armed = MachineConfigResolve(in, &w);
		CHECK(armed.guest_agent_armed);
		CHECK(strcmp(armed.guest_agent_nonce, "0123456789abcdef0123456789abcdef") == 0);

		const LocalEnv bad_cases[][3] = {
			{{"NS_GUEST_AGENT_ARM", "0"}, {"NS_GUEST_AGENT_NONCE", "0123456789abcdef0123456789abcdef"}, {NULL, NULL}},
			{{"NS_GUEST_AGENT_ARM", "1"}, {"NS_GUEST_AGENT_NONCE", "0123456789abcdef0123456789abcde"}, {NULL, NULL}},
			{{"NS_GUEST_AGENT_ARM", "1"}, {"NS_GUEST_AGENT_NONCE", "0123456789ABCDEF0123456789ABCDEF"}, {NULL, NULL}},
			{{"NS_GUEST_AGENT_ARM", "1"}, {"NS_GUEST_AGENT_NONCE", "0123456789abcdef0123456789abcdeg"}, {NULL, NULL}},
			{{"NS_GUEST_AGENT_ARM", "true"}, {"NS_GUEST_AGENT_NONCE", "0123456789abcdef0123456789abcdef"}, {NULL, NULL}},
		};
		for (size_t i = 0; i < sizeof(bad_cases) / sizeof(bad_cases[0]); ++i) {
			in.env_opaque = (void *)bad_cases[i];
			MachineConfig disarmed = MachineConfigResolve(in, &w);
			CHECK(!disarmed.guest_agent_armed);
			CHECK(disarmed.guest_agent_nonce[0] == '\0');
		}
	}

	// --- Issue #328: MachineCapabilityParse & MachineConfigResolve capability ---
	{
		unsetenv("NS_MACHINE_CAPABILITY");
		unsetenv("NS_ARCHITECTURE");
		unsetenv("NS_MACHINE_FORM_FACTOR");
		const char *cw = (const char *)1;

		// Default unset / empty -> faithful, no warning.
		CHECK(MachineCapabilityParse(NULL, NULL, MACHINE_NEWWORLD, &cw) == MACHINE_CAPABILITY_FAITHFUL && cw == NULL);
		cw = (const char *)1;
		CHECK(MachineCapabilityParse("", "", MACHINE_NEWWORLD, &cw) == MACHINE_CAPABILITY_FAITHFUL && cw == NULL);

		// Explicit faithful and enhanced on NewWorld.
		cw = (const char *)1;
		CHECK(MachineCapabilityParse("faithful", NULL, MACHINE_NEWWORLD, &cw) == MACHINE_CAPABILITY_FAITHFUL && cw == NULL);
		cw = (const char *)1;
		CHECK(MachineCapabilityParse("enhanced", NULL, MACHINE_NEWWORLD, &cw) == MACHINE_CAPABILITY_ENHANCED && cw == NULL);
		cw = (const char *)1;
		CHECK(MachineCapabilityParse(NULL, "enhanced", MACHINE_NEWWORLD, &cw) == MACHINE_CAPABILITY_ENHANCED && cw == NULL);
		cw = (const char *)1;
		CHECK(MachineCapabilityParse("enhanced", "faithful", MACHINE_NEWWORLD, &cw) == MACHINE_CAPABILITY_FAITHFUL && cw == NULL);
		cw = (const char *)1;
		CHECK(MachineCapabilityParse("faithful", "enhanced", MACHINE_NEWWORLD, &cw) == MACHINE_CAPABILITY_ENHANCED && cw == NULL);

		// Malformed values (pref or env) cannot opt in; malformed env overrides enhanced pref.
		for (const char *bad : { "Enhanced", "ENHANCED", "1", "true", "enhanced ", "bogus" }) {
			cw = NULL;
			CHECK(MachineCapabilityParse(bad, NULL, MACHINE_NEWWORLD, &cw) == MACHINE_CAPABILITY_FAITHFUL && cw != NULL);
			cw = NULL;
			CHECK(MachineCapabilityParse("enhanced", bad, MACHINE_NEWWORLD, &cw) == MACHINE_CAPABILITY_FAITHFUL && cw != NULL);
		}

		// Unsupported machine profiles refuse enhancement, allow faithful/unset silently.
		for (MachineProfile unsupported : { MACHINE_PARAVIRTUAL, MACHINE_NEWCLASSIC }) {
			cw = (const char *)1;
			CHECK(MachineCapabilityParse(NULL, NULL, unsupported, &cw) == MACHINE_CAPABILITY_FAITHFUL && cw == NULL);
			cw = (const char *)1;
			CHECK(MachineCapabilityParse("faithful", NULL, unsupported, &cw) == MACHINE_CAPABILITY_FAITHFUL && cw == NULL);
			cw = NULL;
			CHECK(MachineCapabilityParse("enhanced", NULL, unsupported, &cw) == MACHINE_CAPABILITY_FAITHFUL && cw != NULL);
			cw = NULL;
			CHECK(MachineCapabilityParse(NULL, "enhanced", unsupported, &cw) == MACHINE_CAPABILITY_FAITHFUL && cw != NULL);
		}

		CHECK(strcmp(MachineCapabilityName(MACHINE_CAPABILITY_FAITHFUL), "faithful") == 0);
		CHECK(strcmp(MachineCapabilityName(MACHINE_CAPABILITY_ENHANCED), "enhanced") == 0);

		// Independence from form factor and non-exposure of Core99 / host service experiments.
		struct LocalEnv { const char *k; const char *v; };
		auto lookup_list = [](const char *name, void *opaque) -> const char * {
			const LocalEnv *items = (const LocalEnv *)opaque;
			for (int i = 0; items[i].k; ++i)
				if (strcmp(items[i].k, name) == 0)
					return items[i].v;
			return NULL;
		};
		const LocalEnv empty_env[] = { {NULL, NULL} };
		MachineConfigInputs base_in = { "newworld", lookup_list, (void *)empty_env, NULL, "desktop", NULL };
		MachineConfig def_cfg = MachineConfigResolve(base_in, &cw);
		CHECK(cw == NULL && def_cfg.capability == MACHINE_CAPABILITY_FAITHFUL);
		CHECK(!def_cfg.experimental_tau);

		MachineConfigInputs enh_desktop_in = { "newworld", lookup_list, (void *)empty_env, NULL, "desktop", "enhanced" };
		MachineConfig enh_desktop = MachineConfigResolve(enh_desktop_in, &cw);
		CHECK(cw == NULL && enh_desktop.capability == MACHINE_CAPABILITY_ENHANCED);
		CHECK(enh_desktop.form_factor == MACHINE_FORM_DESKTOP);
		CHECK(enh_desktop.graduated_gate_bits == def_cfg.graduated_gate_bits);
		CHECK(enh_desktop.uses_mmio_bus == def_cfg.uses_mmio_bus);
		CHECK(enh_desktop.heavy_68k == def_cfg.heavy_68k);
		CHECK(!enh_desktop.ati_display_probe && !enh_desktop.ati_apertures && !enh_desktop.ati_agp_topology);
		CHECK(!enh_desktop.ati_r100_identity && !enh_desktop.ati_rage128ps_identity);
		CHECK(!enh_desktop.sheepstation_display && enh_desktop.sheepstation_display_accel == MACHINE_SHEEPSTATION_DISPLAY_ACCEL_OFF);
		CHECK(!enh_desktop.guest_agent_armed);
		CHECK(!enh_desktop.experimental_tau);

		MachineConfigInputs enh_laptop_in = { "newworld", lookup_list, (void *)empty_env, NULL, "laptop", "enhanced" };
		MachineConfig enh_laptop = MachineConfigResolve(enh_laptop_in, &cw);
		CHECK(cw == NULL && enh_laptop.capability == MACHINE_CAPABILITY_ENHANCED);
		CHECK(enh_laptop.form_factor == MACHINE_FORM_LAPTOP);

		// NewClassic architecture forces faithful even with enhanced pref.
		MachineConfigInputs nc_enh_in = { "newworld", lookup_list, (void *)empty_env, "newclassic", "desktop", "enhanced" };
		MachineConfig nc_enh = MachineConfigResolve(nc_enh_in, &cw);
		CHECK(cw != NULL && nc_enh.profile == MACHINE_NEWCLASSIC);
		CHECK(nc_enh.capability == MACHINE_CAPABILITY_FAITHFUL);
	}

	// --- #323: Experimental MPC7400 TAU switch & synthetic temperature resolution ---
	{
		struct LocalEnv { const char *k; const char *v; };
		auto lookup_list = [](const char *name, void *opaque) -> const char * {
			const LocalEnv *items = (const LocalEnv *)opaque;
			for (int i = 0; items[i].k; ++i)
				if (strcmp(items[i].k, name) == 0)
					return items[i].v;
			return NULL;
		};
		const char *w = NULL;

		// Default-off across paravirtual, newworld, and newclassic; default synthetic temp = 45 C.
		for (const char *prof : { "paravirtual", "newworld", "newclassic" }) {
			const LocalEnv empty_env[] = { {NULL, NULL} };
			MachineConfigInputs in = {};
			in.machine_pref = prof;
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)empty_env;
			w = (const char *)1;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w == NULL);
			CHECK(c.experimental_tau == false);
			CHECK(c.experimental_tau_temp_c == kMachineExperimentalTauDefaultTempC);
			CHECK(c.experimental_tau_temp_c == 45u);
		}

		// Explicit NS_EXPERIMENTAL_TAU=1 enables it; off spellings disable without warning.
		{
			const LocalEnv on_env[] = {
				{"NS_EXPERIMENTAL_TAU", "1"},
				{"NS_EXPERIMENTAL_TAU_TEMP_C", "60"},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)on_env;
			w = (const char *)1;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w == NULL);
			CHECK(c.experimental_tau == true);
			CHECK(c.experimental_tau_temp_c == 60u);
		}

		for (const char *off_val : { "0", "off", "false", "no", "" }) {
			const LocalEnv off_env[] = {
				{"NS_EXPERIMENTAL_TAU", off_val},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)off_env;
			w = (const char *)1;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w == NULL);
			CHECK(c.experimental_tau == false);
		}

		// Unknown NS_EXPERIMENTAL_TAU values force off with a warning.
		for (const char *bad_tau : { "true", "on", "yes", "bogus" }) {
			const LocalEnv bad_env[] = {
				{"NS_EXPERIMENTAL_TAU", bad_tau},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)bad_env;
			w = NULL;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w != NULL);
			CHECK(c.experimental_tau == false);
		}

		// Boundary temperatures 0 and 127 succeed cleanly; out-of-range/malformed fall back to 45 with warning.
		for (const char *valid_t : { "0", "45", "60", "127" }) {
			const LocalEnv t_env[] = {
				{"NS_EXPERIMENTAL_TAU", "1"},
				{"NS_EXPERIMENTAL_TAU_TEMP_C", valid_t},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)t_env;
			w = (const char *)1;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w == NULL);
			CHECK(c.experimental_tau == true);
			CHECK(c.experimental_tau_temp_c == (uint8_t)strtoul(valid_t, NULL, 10));
		}
		for (const char *bad_t : { "-1", "128", "999", "45C", "abc", "+45" }) {
			const LocalEnv t_env[] = {
				{"NS_EXPERIMENTAL_TAU", "1"},
				{"NS_EXPERIMENTAL_TAU_TEMP_C", bad_t},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)t_env;
			w = NULL;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w != NULL);
			CHECK(c.experimental_tau_temp_c == kMachineExperimentalTauDefaultTempC);
		}

		// Standalone accessors honor env.
		unsetenv("NS_EXPERIMENTAL_TAU");
		unsetenv("NS_EXPERIMENTAL_TAU_TEMP_C");
		CHECK(MachineExperimentalTauEnabled() == false);
		CHECK(MachineExperimentalTauTempC() == 45u);
		setenv("NS_EXPERIMENTAL_TAU", "1", 1);
		setenv("NS_EXPERIMENTAL_TAU_TEMP_C", "60", 1);
		CHECK(MachineExperimentalTauEnabled() == true);
		CHECK(MachineExperimentalTauTempC() == 60u);
		unsetenv("NS_EXPERIMENTAL_TAU");
		unsetenv("NS_EXPERIMENTAL_TAU_TEMP_C");
	}

	// --- #329: Double-gated single-CPU Core99 G4 lab switch ---
	{
		struct LocalEnv { const char *k; const char *v; };
		auto lookup_list = [](const char *name, void *opaque) -> const char * {
			const LocalEnv *items = (const LocalEnv *)opaque;
			for (int i = 0; items[i].k; ++i)
				if (strcmp(items[i].k, name) == 0)
					return items[i].v;
			return NULL;
		};
		const char *w = NULL;

		// Default-off across paravirtual, newworld (faithful/enhanced), and newclassic.
		for (const char *prof : { "paravirtual", "newworld", "newclassic" }) {
			const LocalEnv empty_env[] = { {NULL, NULL} };
			MachineConfigInputs in = {};
			in.machine_pref = prof;
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)empty_env;
			w = (const char *)1;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w == NULL);
			CHECK(c.experimental_core99_g4 == false);
		}
		{
			const LocalEnv empty_env[] = { {NULL, NULL} };
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.machine_capability_pref = "enhanced";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)empty_env;
			w = (const char *)1;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w == NULL);
			CHECK(c.capability == MACHINE_CAPABILITY_ENHANCED);
			CHECK(c.experimental_core99_g4 == false);
			CHECK(c.experimental_tau == false);
		}

		// Setting NS_EXPERIMENTAL_CORE99_G4=1 on faithful, paravirtual, or newclassic
		// MUST warn and keep Core99 G4 (and coupled TAU) OFF.
		{
			const LocalEnv env1[] = { {"NS_EXPERIMENTAL_CORE99_G4", "1"}, {NULL, NULL} };
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.machine_capability_pref = "faithful";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)env1;
			w = NULL;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w != NULL);
			CHECK(c.capability == MACHINE_CAPABILITY_FAITHFUL);
			CHECK(c.experimental_core99_g4 == false);
			CHECK(c.experimental_tau == false);
		}
		for (const char *bad_prof : { "paravirtual", "newclassic" }) {
			const LocalEnv env1[] = {
				{"NS_MACHINE_CAPABILITY", "enhanced"},
				{"NS_EXPERIMENTAL_CORE99_G4", "1"},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = bad_prof;
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)env1;
			w = NULL;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w != NULL);
			CHECK(c.experimental_core99_g4 == false);
			CHECK(c.experimental_tau == false);
		}

		// NewWorld + enhanced + NS_EXPERIMENTAL_CORE99_G4=1 enables Core99 G4 and couples TAU.
		{
			const LocalEnv env1[] = {
				{"NS_MACHINE_CAPABILITY", "enhanced"},
				{"NS_EXPERIMENTAL_CORE99_G4", "1"},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)env1;
			w = (const char *)1;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w == NULL);
			CHECK(c.capability == MACHINE_CAPABILITY_ENHANCED);
			CHECK(c.experimental_core99_g4 == true);
			CHECK(c.experimental_tau == true);
		}

		// NS_NVRAM_NATIVE_WIRE=1 conflicts with Core99 G4 (MMIO_MAX_SPARSE=4):
		// must warn, force Core99 G4 off, and NOT auto-couple TAU.
		{
			const LocalEnv wire_env[] = {
				{"NS_MACHINE_CAPABILITY", "enhanced"},
				{"NS_EXPERIMENTAL_CORE99_G4", "1"},
				{"NS_NVRAM_NATIVE_WIRE", "1"},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)wire_env;
			w = NULL;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w != NULL);
			CHECK(c.experimental_core99_g4 == false);
			CHECK(c.experimental_tau == false);
		}
		{
			const LocalEnv wire_tau_env[] = {
				{"NS_MACHINE_CAPABILITY", "enhanced"},
				{"NS_EXPERIMENTAL_CORE99_G4", "1"},
				{"NS_NVRAM_NATIVE_WIRE", "1"},
				{"NS_EXPERIMENTAL_TAU", "1"},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)wire_tau_env;
			w = NULL;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w != NULL);
			CHECK(c.experimental_core99_g4 == false);
			CHECK(c.experimental_tau == true);
		}

		// Explicit NS_EXPERIMENTAL_TAU=0 disables TAU while keeping Core99 G4 active.
		{
			const LocalEnv env1[] = {
				{"NS_MACHINE_CAPABILITY", "enhanced"},
				{"NS_EXPERIMENTAL_CORE99_G4", "1"},
				{"NS_EXPERIMENTAL_TAU", "0"},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)env1;
			w = (const char *)1;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w == NULL);
			CHECK(c.experimental_core99_g4 == true);
			CHECK(c.experimental_tau == false);
		}

		// Off spellings disable without warning; malformed values warn and force off.
		for (const char *off_val : { "0", "off", "false", "no", "" }) {
			const LocalEnv off_env[] = {
				{"NS_MACHINE_CAPABILITY", "enhanced"},
				{"NS_EXPERIMENTAL_CORE99_G4", off_val},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)off_env;
			w = (const char *)1;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w == NULL);
			CHECK(c.experimental_core99_g4 == false);
		}
		for (const char *bad_val : { "true", "on", "yes", "bogus" }) {
			const LocalEnv bad_env[] = {
				{"NS_MACHINE_CAPABILITY", "enhanced"},
				{"NS_EXPERIMENTAL_CORE99_G4", bad_val},
				{NULL, NULL}
			};
			MachineConfigInputs in = {};
			in.machine_pref = "newworld";
			in.env_lookup = lookup_list;
			in.env_opaque = (void *)bad_env;
			w = NULL;
			MachineConfig c = MachineConfigResolve(in, &w);
			CHECK(w != NULL);
			CHECK(c.experimental_core99_g4 == false);
		}

		// Standalone accessor respects double-gating and NS_NVRAM_NATIVE_WIRE=1 too.
		unsetenv("NS_MACHINE");
		unsetenv("NS_NW_TRAMPOLINE");
		unsetenv("NS_ARCHITECTURE");
		unsetenv("NS_MACHINE_CAPABILITY");
		unsetenv("NS_EXPERIMENTAL_CORE99_G4");
		unsetenv("NS_NVRAM_NATIVE_WIRE");
		CHECK(MachineExperimentalCore99G4Enabled() == false);
		setenv("NS_MACHINE", "newworld", 1);
		setenv("NS_EXPERIMENTAL_CORE99_G4", "1", 1);
		CHECK(MachineExperimentalCore99G4Enabled() == false);
		setenv("NS_MACHINE_CAPABILITY", "faithful", 1);
		CHECK(MachineExperimentalCore99G4Enabled() == false);
		setenv("NS_MACHINE_CAPABILITY", "enhanced", 1);
		CHECK(MachineExperimentalCore99G4Enabled() == true);
		setenv("NS_NVRAM_NATIVE_WIRE", "1", 1);
		CHECK(MachineExperimentalCore99G4Enabled() == false);
		unsetenv("NS_NVRAM_NATIVE_WIRE");
		CHECK(MachineExperimentalCore99G4Enabled() == true);
		setenv("NS_ARCHITECTURE", "newclassic", 1);
		CHECK(MachineExperimentalCore99G4Enabled() == false);
		unsetenv("NS_ARCHITECTURE");
		unsetenv("NS_MACHINE_CAPABILITY");
		unsetenv("NS_EXPERIMENTAL_CORE99_G4");
		unsetenv("NS_MACHINE");
	}

	printf(failures ? "RESULT: %d FAILURES\n" : "RESULT: ALL PASS\n", failures);
	return failures ? 1 : 0;
}
