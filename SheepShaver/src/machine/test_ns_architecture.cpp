// #2871: offline checks for the pure system-architecture choice
// (SheepShaver/src/include/ns_architecture.h). The effects (newclassic refusal,
// XLATE request, ROM scope) live in main_unix.cpp and are measured by the boot receipts.
#include "ns_architecture.h"
#include "ns_guest_vm.h"
#include "ns_wp3.h"

#include <stdio.h>
#include <string.h>
#include <initializer_list>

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

static ns_architecture_choice pick(const char *env, const char *pref, const char *vm_off,
                                   const char *xlate)
{
	ns_architecture_env e;
	e.env = env;
	e.pref = pref;
	e.vm_off = vm_off;
	e.xlate = xlate;
	return ns_architecture_choose(e);
}

static bool is(const ns_architecture_choice &c, ns_architecture_t a, const char *source)
{
	return c.arch == a && c.source != NULL && strcmp(c.source, source) == 0;
}


// #3451: the scoped guest VM default. An in-scope launch (NewWorld, Coherent lane and
// architecture, XLATE, exact v02.28, base-zero 128/256/512/768 MiB with
// the Stage 6 prerequisites) and its decision for a given NS_M18_GUEST_VM_OFF value.
static ns_guest_vm_scope_inputs in_scope(uint32_t ram)
{
	ns_guest_vm_scope_inputs s;
	s.newworld = true;
	s.coherent_lane = true;
	s.arch = NS_ARCHITECTURE_COHERENT;
	s.xlate = true;
	s.exact_v0228 = true;
	s.ram_base = 0;
	s.ram_size = ram;
	s.producer_only = false;
	s.trampoline = true;
	s.nk_supervisor = true;
	s.edp_redirect = false;
	return s;
}

static ns_guest_vm_decision vm_decide(const char *vm_off, const ns_guest_vm_scope_inputs &s)
{
	static char scratch[24];
	return ns_guest_vm_decide(vm_off, s, scratch, sizeof scratch);
}

static void test_guest_vm_scoped_default(void)
{
	// In scope and unset (or empty) -> guest-controlled, with the scope named in the source.
	for (uint32_t ram : {0x08000000u, 0x10000000u, 0x20000000u, 0x30000000u}) {
		ns_guest_vm_decision d = vm_decide(NULL, in_scope(ram));
		expect(d.guest_controlled && !d.explicit_value && d.out_of_scope == NULL,
		       "in scope + unset -> guest-controlled");
		d = vm_decide("", in_scope(ram));
		expect(d.guest_controlled && !d.explicit_value, "in scope + empty counts as unset");
	}
	expect(strcmp(vm_decide(NULL, in_scope(0x10000000u)).source,
	              "default(scope=exact-v02.28/coherent/256MiB)") == 0, "in-scope source text");

	// Every out-of-scope case -> hybrid, each with its own reason.
	struct Case { const char *why; ns_guest_vm_scope_inputs s; };
	ns_guest_vm_scope_inputs b = in_scope(0x10000000u);
	Case cases[16];
	unsigned n = 0;
	ns_guest_vm_scope_inputs t;
	t = b; t.ram_size = 0x04000000u; cases[n++] = {"64MiB", t};
	t = b; t.ram_size = 0x40000000u; cases[n++] = {"1024MiB", t};
	t = b; t.newworld = false; cases[n++] = {"not-NewWorld", t};
	t = b; t.coherent_lane = false; cases[n++] = {"no-coherent-lane", t};
	t = b; t.arch = NS_ARCHITECTURE_NEWCLASSIC; cases[n++] = {"newclassic", t};
	t = b; t.xlate = false; cases[n++] = {"xlate-not-requested", t};
	t = b; t.exact_v0228 = false; cases[n++] = {"rom-not-exact-v02.28", t};   // v02.27/13/21
	t = b; t.ram_base = 0x10000000u; cases[n++] = {"ram-base-nonzero", t};
	t = b; t.producer_only = true; cases[n++] = {"ram-producer-probe", t};
	t = b; t.trampoline = false; cases[n++] = {"no-real-trampoline-nk-entry", t};
	t = b; t.nk_supervisor = false; cases[n++] = {"no-real-trampoline-nk-entry", t};
	t = b; t.edp_redirect = true; cases[n++] = {"legacy-edp-redirect", t};
	for (unsigned i = 0; i < n; ++i) {
		const ns_guest_vm_decision d = vm_decide(NULL, cases[i].s);
		char want[96];
		snprintf(want, sizeof want, "default(out-of-scope: %s)", cases[i].why);
		expect(!d.guest_controlled && d.out_of_scope != NULL &&
		       strcmp(d.out_of_scope, cases[i].why) == 0 && strcmp(d.source, want) == 0,
		       cases[i].why);
	}
	// The most fundamental reason is named first: OldWorld at 64 MiB says not-NewWorld.
	t = b; t.newworld = false; t.ram_size = 0x04000000u;
	expect(strcmp(vm_decide(NULL, t).out_of_scope, "not-NewWorld") == 0, "reason order");

	// Explicit 0 -> guest-controlled everywhere, with the byte-identical pre-#3451 source
	// (SiliconSheep and the e2e lanes parse it); it still records what the default would be.
	ns_guest_vm_decision d = vm_decide("0", b);
	expect(d.guest_controlled && d.explicit_value && strcmp(d.source, "NS_M18_GUEST_VM_OFF=0") == 0,
	       "explicit 0 in scope");
	t = b; t.ram_size = 0x04000000u;
	d = vm_decide("0", t);
	expect(d.guest_controlled && d.explicit_value && strcmp(d.out_of_scope, "64MiB") == 0,
	       "explicit 0 out of scope is still guest-controlled (64 MiB refusal happens later)");
	expect(vm_decide("0x", b).guest_controlled, "leading-0 rule unchanged");

	// Explicit 1 (or any other value) -> hybrid, even in scope.
	d = vm_decide("1", b);
	expect(!d.guest_controlled && d.explicit_value && d.out_of_scope == NULL &&
	       strcmp(d.source, "NS_M18_GUEST_VM_OFF=1") == 0, "explicit 1 opts out in scope");
	expect(!vm_decide("yes", b).guest_controlled, "any other value opts out");

	// Retired "routed" is refused and treated as unset -> Coherent default.
	ns_architecture_choice c = pick("routed", NULL, NULL, NULL);
	expect(c.refused_value && is(c, NS_ARCHITECTURE_COHERENT, "default"),
	       "NS_ARCHITECTURE=routed refused -> coherent default");
	c = pick(NULL, "routed", NULL, NULL);
	expect(c.refused_value && is(c, NS_ARCHITECTURE_COHERENT, "default"),
	       "architecture routed pref refused -> coherent default");
}

int main(void)
{
    ns_architecture_ram512_scope scope = {0, 0x20000000u, NS_ARCHITECTURE_COHERENT,
        true, true, true, true, true, true, true, true, true};
    expect(ns_architecture_ram512_refusal(scope) == NULL, "exact512 runtime scope admitted");
    bool *requirements[] = {&scope.exact_rom, &scope.xlate, &scope.consistent_top,
        &scope.carve, &scope.default_parcel, &scope.default_staging, &scope.trampoline, &scope.nk_supervisor};
    for (unsigned i=0; i<sizeof(requirements)/sizeof(requirements[0]); ++i) {
        *requirements[i] = false;
        expect(ns_architecture_ram512_refusal(scope) != NULL, "each runtime512 prerequisite refuses independently");
        *requirements[i] = true;
    }
    scope.base=0x1000; expect(ns_architecture_ram512_refusal(scope)!=NULL,"512 nonzero base refuses"); scope.base=0;
    scope.size=0x10000000u; expect(ns_architecture_ram512_refusal(scope)!=NULL,"512 predicate does not authorize256"); scope.size=0x20000000u;
    scope.architecture=NS_ARCHITECTURE_NEWCLASSIC; expect(ns_architecture_ram512_refusal(scope)!=NULL,"512 NewClassic refuses");

    scope.architecture = NS_ARCHITECTURE_COHERENT;
    for (uint32_t capacity : {0x04000000u, 0x08000000u, 0x10000000u, 0x20000000u, 0x30000000u, 0x40000000u}) {
        scope.size = capacity;
        expect(ns_architecture_ram_refusal(scope, true) == NULL, "bounded producer scope admitted");
        const bool nondefault = capacity != 0x10000000u;
        expect((ns_architecture_ram_refusal(scope, false) == NULL) == nondefault,
               "every nondefault qualified capacity shares ordinary runtime scope");
        expect((ns_architecture_ram512_refusal(scope) == NULL) == (capacity == 0x20000000u),
               "legacy512 API remains narrow despite common admission");
        for (unsigned i = 0; i < sizeof(requirements)/sizeof(requirements[0]); ++i) {
            *requirements[i] = false;
            expect(ns_architecture_ram_refusal(scope, true) != NULL, "each producer prerequisite refuses");
            if (nondefault)
                expect(ns_architecture_ram_refusal(scope, false) != NULL,
                       "each ordinary nondefault prerequisite refuses");
            *requirements[i] = true;
        }
    }
    scope.size = 0x06000000u;
    expect(ns_architecture_ram_refusal(scope, true) != NULL, "unlisted producer capacity refused");
    scope.size = 0x08000000u;
    scope.base = 0x1000;
    expect(ns_architecture_ram_refusal(scope, true) != NULL, "producer nonzero base refused");
    scope.base = 0;
    scope.architecture = NS_ARCHITECTURE_NEWCLASSIC;
    expect(ns_architecture_ram_refusal(scope, true) != NULL, "producer alternative architecture refused");
    expect(NewWorldRamLegacyExperimentsOffFor(NULL, NULL), "no legacy experiment admitted");
    expect(NewWorldRamLegacyExperimentsOffFor("0", "yes"), "historical experiments use literal1 only");
    expect(!NewWorldRamLegacyExperimentsOffFor("1", NULL), "PMDT experiment conflicts with guest PageMap");
    expect(!NewWorldRamLegacyExperimentsOffFor(NULL, "1"), "alias experiment conflicts with guest PageMap");
    expect(NewWorldRamDefaultClaimPolicyFor(NULL, NULL), "unset claim policy admitted");
    expect(NewWorldRamDefaultClaimPolicyFor("", "0"), "literal zero topdown is off");
    for (const char *base : {"0", "0x1000000", "bad"})
        expect(!NewWorldRamDefaultClaimPolicyFor(base, NULL), "every nonempty claim-base overrides");
    for (const char *topdown : {"1", "off", "00"})
        expect(!NewWorldRamDefaultClaimPolicyFor(NULL, topdown), "topdown reader uses literal zero only");

    // Unset: Coherent Memory by default.
    ns_architecture_choice c = pick(NULL, NULL, NULL, NULL);
	expect(is(c, NS_ARCHITECTURE_COHERENT, "default"), "unset -> coherent default");
	expect(!c.explicit_coherent && !c.refused_value && c.value == NULL, "unset -> not explicit");
	c = pick("", "", "", NULL);
	expect(is(c, NS_ARCHITECTURE_COHERENT, "default"), "empty -> coherent default");

	// The two active names, from env and from the pref.
	c = pick("coherent", NULL, NULL, NULL);
	expect(is(c, NS_ARCHITECTURE_COHERENT, "env") && c.explicit_coherent, "env coherent explicit");
	c = pick(NULL, "coherent", NULL, NULL);
	expect(is(c, NS_ARCHITECTURE_COHERENT, "pref") && c.explicit_coherent, "pref coherent explicit");
	expect(is(pick("newclassic", NULL, NULL, NULL), NS_ARCHITECTURE_NEWCLASSIC, "env"), "env newclassic");
	expect(is(pick(NULL, "newclassic", NULL, NULL), NS_ARCHITECTURE_NEWCLASSIC, "pref"), "pref newclassic");

	// The env wins over the pref; an empty env falls through to the pref.
	expect(is(pick("newclassic", "coherent", NULL, NULL), NS_ARCHITECTURE_NEWCLASSIC, "env"), "env beats pref");
	expect(is(pick("coherent", "newclassic", NULL, NULL), NS_ARCHITECTURE_COHERENT, "env"), "env beats pref (2)");
	expect(is(pick("", "newclassic", NULL, NULL), NS_ARCHITECTURE_NEWCLASSIC, "pref"), "empty env -> pref");

	// Retired "routed" and unknown values are refused and treated as unset.
	c = pick("routed", NULL, NULL, NULL);
	expect(c.refused_value && is(c, NS_ARCHITECTURE_COHERENT, "default"), "env routed refused");
	c = pick(NULL, "routed", NULL, NULL);
	expect(c.refused_value && is(c, NS_ARCHITECTURE_COHERENT, "default"), "pref routed refused");
	c = pick("Coherent", NULL, NULL, NULL);
	expect(c.refused_value && is(c, NS_ARCHITECTURE_COHERENT, "default"), "case mismatch refused");
	c = pick(NULL, "flat", NULL, NULL);
	expect(c.refused_value && is(c, NS_ARCHITECTURE_COHERENT, "default"), "unknown pref refused");

	// Guest VM on (rsrc_patches.cpp: a leading '0') stays on Coherent Memory; newclassic stays newclassic.
	expect(ns_architecture_vm_on_requested("0") && ns_architecture_vm_on_requested("0x"), "vm on");
	expect(!ns_architecture_vm_on_requested("1") && !ns_architecture_vm_on_requested("") &&
	       !ns_architecture_vm_on_requested(NULL), "vm off");
	c = pick(NULL, NULL, "0", NULL);
	expect(is(c, NS_ARCHITECTURE_COHERENT, "default") && !c.explicit_coherent,
	       "default vm on -> default coherent");
	c = pick("coherent", NULL, "0", NULL);
	expect(is(c, NS_ARCHITECTURE_COHERENT, "env") && c.explicit_coherent,
	       "explicit coherent + vm on -> explicit coherent");
	expect(is(pick("newclassic", NULL, "0", NULL), NS_ARCHITECTURE_NEWCLASSIC, "env"),
	       "newclassic + vm on stays newclassic");
	expect(is(pick(NULL, NULL, "1", NULL), NS_ARCHITECTURE_COHERENT, "default"), "vm explicitly off");

	// Names.
	expect(!strcmp(ns_architecture_name(NS_ARCHITECTURE_COHERENT), "coherent") &&
	       !strcmp(ns_architecture_name(NS_ARCHITECTURE_NEWCLASSIC), "newclassic"), "names");

	// Coherent VM-on RAM admission (128/256/512/768 MiB; 64/1024 MiB excluded).
	expect(!NewWorldRamCoherentVmOnCapacity(0x04000000u), "64 MiB excluded from Coherent VM-on");
	expect(NewWorldRamCoherentVmOnCapacity(0x08000000u), "128 MiB admitted for Coherent VM-on");
	expect(NewWorldRamCoherentVmOnCapacity(0x10000000u), "256 MiB admitted for Coherent VM-on");
	expect(NewWorldRamCoherentVmOnCapacity(0x20000000u), "512 MiB admitted for Coherent VM-on");
	expect(NewWorldRamCoherentVmOnCapacity(0x30000000u), "768 MiB admitted for Coherent VM-on");
	expect(!NewWorldRamCoherentVmOnCapacity(0x40000000u), "1024 MiB excluded from Coherent VM-on");
	expect(!NewWorldRamCoherentVmOnCapacity(0x50000000u), "unlisted capacity excluded from Coherent VM-on");
	{
		ns_architecture_ram_scope vmon = {0, 0x08000000u, NS_ARCHITECTURE_COHERENT,
			true, true, false, true, true, true, true, true, true};
		expect(ns_architecture_ram_refusal(vmon, false) == NULL,
		       "128 MiB admitted for Coherent VM-on");
		expect(ns_architecture_ram_refusal(vmon, true) != NULL,
		       "producer-only still refuses VM-on");

		vmon.size = 0x20000000u;
		expect(ns_architecture_ram_refusal(vmon, false) == NULL,
		       "512 MiB admitted for Coherent VM-on");
		expect(ns_architecture_ram512_refusal(vmon) == NULL,
		       "legacy 512 API admits Coherent VM-on");
		expect(ns_architecture_ram_refusal(vmon, true) != NULL,
		       "512 MiB producer-only refuses VM-on");

		vmon.exact_rom = false;
		expect(ns_architecture_ram_refusal(vmon, false) != NULL,
		       "non-v02.28 still refused for 512 MiB Coherent VM-on");
		vmon.exact_rom = true;

		vmon.size = 0x04000000u;
		expect(ns_architecture_ram_refusal(vmon, false) != NULL,
		       "64 MiB still refused under Coherent VM-on");
		vmon.size = 0x30000000u;
		expect(ns_architecture_ram_refusal(vmon, false) == NULL,
		       "768 MiB admitted for Coherent VM-on");
		vmon.size = 0x40000000u;
		expect(ns_architecture_ram_refusal(vmon, false) != NULL,
		       "1024 MiB refused under Coherent VM-on");
	}

	// Stage 4: WP3-K Stage 6 (edp-one-page) auto-arming for Coherent VM-on.
	{
		NsWp3State &st = ns_wp3_state();
		st = {};
		st.initialized = true;
		st.no_dec_ipl_copy = true;
		st.trap_latch = true;
		st.rfi_latch = true;
		st.edp_one_page = false;
		expect(!ns_wp3_auto_arm_edp_one_page(true, stdout),
		       "auto-arm refuses when legacy EDP redirect is armed");
		expect(!ns_wp3_edp_one_page() && ns_wp3_rfi_latch(),
		       "refused auto-arm leaves WP3 state unchanged");
		expect(ns_wp3_auto_arm_edp_one_page(false, stdout),
		       "auto-arm enables Stage 6 when redirect is off");
		expect(ns_wp3_edp_one_page() && ns_wp3_rfi_latch() &&
		       ns_wp3_no_dec_ipl_copy() && ns_wp3_trap_latch(),
		       "auto-arm sets edp_one_page and preserves rfi_latch and other stages");
		expect(ns_wp3_auto_arm_edp_one_page(true, stdout),
		       "already-armed Stage 6 is idempotent");
		// Explicit opt-out of rfi_latch stays off after auto-arm.
		st = {};
		st.initialized = true;
		st.no_dec_ipl_copy = true;
		st.trap_latch = true;
		st.rfi_latch = false;
		st.edp_one_page = false;
		expect(ns_wp3_auto_arm_edp_one_page(false, stdout),
		       "auto-arm succeeds when rfi_latch was explicitly opted out");
		expect(ns_wp3_edp_one_page() && !ns_wp3_rfi_latch(),
		       "auto-arm preserves explicit rfi_latch=false opt-out");
		st = {};
	}

	test_guest_vm_scoped_default();

	if (failures) {
		fprintf(stderr, "test_ns_architecture: %d of %d checks FAILED\n", failures, checks);
		return 1;
	}
	printf("test_ns_architecture: %d checks passed\n", checks);
	return 0;
}
