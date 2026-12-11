// Unit tests for extfs_unit62_state.h (#1650).  Built and run by `make test-extfs-unit62-state`.
#include "extfs_unit62_state.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static NsUnit62Inputs ready(void)
{
	NsUnit62Inputs in = {};
	in.gate_on = true;
	in.newworld = true;
	in.extfs_mounted = true;
	in.utable_readable = true;
	in.unit_count = 128;
	in.unit62_handle = 0;
	in.extfs_dqe_found = true;
	in.disk_driver_open = false;
	in.disk_volume_count = 0;
	in.classic_path_armed = false;
	in.coherent_vmon_active = false;
	return in;
}

int main()
{
	NsUnit62Inputs in = ready();
	assert(ns_unit62_decide(in) == NS_UNIT62_INSTALL);

	in = ready(); in.gate_on = false;
	assert(ns_unit62_decide(in) == NS_UNIT62_OFF);
	// Gate off must win over every other input: a default boot never reads anything else.
	in.newworld = false; in.utable_readable = false; in.disk_volume_count = 3;
	assert(ns_unit62_decide(in) == NS_UNIT62_OFF);

	in = ready(); in.newworld = false;
	assert(ns_unit62_decide(in) == NS_UNIT62_NOT_NEWWORLD);

	in = ready(); in.extfs_mounted = false;
	assert(ns_unit62_decide(in) == NS_UNIT62_WAIT_EXTFS);

	in = ready(); in.utable_readable = false;
	assert(ns_unit62_decide(in) == NS_UNIT62_REFUSE_UTABLE);
	in = ready(); in.unit_count = 62;		// units 0..61 only: slot 62 does not exist
	assert(ns_unit62_decide(in) == NS_UNIT62_REFUSE_UTABLE);
	in = ready(); in.unit_count = 63;
	assert(ns_unit62_decide(in) == NS_UNIT62_INSTALL);

	// Never install over a live DCE, whoever owns it.
	in = ready(); in.unit62_handle = 0x00987654;
	assert(ns_unit62_decide(in) == NS_UNIT62_ALREADY_LIVE);

	in = ready(); in.extfs_dqe_found = false;
	assert(ns_unit62_decide(in) == NS_UNIT62_REFUSE_NO_DQE);

	in = ready(); in.classic_path_armed = true;
	assert(ns_unit62_decide(in) == NS_UNIT62_REFUSE_CLASSIC);

	// A non-empty backend would be _AddDrive'd a second time by DiskOpen().
	in = ready(); in.disk_volume_count = 1;
	assert(ns_unit62_decide(in) == NS_UNIT62_REFUSE_DRIVES);
	in = ready(); in.disk_driver_open = true;
	assert(ns_unit62_decide(in) == NS_UNIT62_REFUSE_DRIVES);

	for (int v = NS_UNIT62_OFF; v <= NS_UNIT62_INSTALL; v++)
		assert(ns_unit62_verdict_name((NsUnit62Verdict)v)[0] != '?');

	// Census: aggregation by the full tuple, totals always reconcile.
	static NsDiskCensus c = {};
	ns_disk_census_record(&c, 'C', 1, 7, -56);
	ns_disk_census_record(&c, 'C', 1, 7, -56);
	ns_disk_census_record(&c, 'C', 1, 7, 0);		// different result -> own row
	ns_disk_census_record(&c, 'S', 1, 43, 0);
	ns_disk_census_record(&c, 'P', 1, 0, -56);
	assert(c.used == 4 && c.total == 5 && c.overflow == 0);
	assert(ns_disk_census_count(&c, 'C', 1) == 3);
	assert(ns_disk_census_count(&c, 'P', 1) == 1);
	assert(ns_disk_census_count(&c, 'P', 2) == 0);

	// Overflow is counted, not dropped.
	static NsDiskCensus o = {};
	for (int i = 0; i < NS_DISK_CENSUS_ROWS + 5; i++)
		ns_disk_census_record(&o, 'S', (int16_t)i, 8, -56);
	assert(o.used == NS_DISK_CENSUS_ROWS && o.overflow == 5 && o.total == (uint64_t)NS_DISK_CENSUS_ROWS + 5);
	uint64_t sum = o.overflow;
	for (unsigned i = 0; i < o.used; i++)
		sum += o.rows[i].count;
	assert(sum == o.total);

	// #2298: which final verdicts must hand the #1858 [$0] word back to the reseed.
	// The classic-armed input is the measured crash; verify it reaches that verdict.
	in = ready();
	in.classic_path_armed = true;
	assert(ns_unit62_decide(in) == NS_UNIT62_REFUSE_CLASSIC);
	assert(ns_unit62_verdict_leaves_extfs_unbacked(ns_unit62_decide(in)));
	assert(ns_unit62_verdict_leaves_extfs_unbacked(NS_UNIT62_REFUSE_DRIVES));
	assert(ns_unit62_verdict_leaves_extfs_unbacked(NS_UNIT62_REFUSE_UTABLE));
	assert(!ns_unit62_verdict_leaves_extfs_unbacked(NS_UNIT62_INSTALL));
	assert(!ns_unit62_verdict_leaves_extfs_unbacked(NS_UNIT62_ALREADY_LIVE));
	assert(!ns_unit62_verdict_leaves_extfs_unbacked(NS_UNIT62_REFUSE_NO_DQE));
	assert(!ns_unit62_verdict_leaves_extfs_unbacked(NS_UNIT62_OFF));
	assert(!ns_unit62_verdict_leaves_extfs_unbacked(NS_UNIT62_NOT_NEWWORLD));
	assert(!ns_unit62_verdict_leaves_extfs_unbacked(NS_UNIT62_WAIT_EXTFS));

	// Coherent VM-on (ns_coherent_vmon_active == true) must INSTALL: refusing it
	// stalled 9.2.2 Shut Down on every default installer-CD boot (#3494).
	in = ready();
	assert(ns_unit62_decide(in) == NS_UNIT62_INSTALL);  // VM-off control
	in.coherent_vmon_active = true;
	assert(ns_unit62_decide(in) == NS_UNIT62_INSTALL);

	// #3737: New Classic (newworld=false, newclassic=true) unit-62 admission.
	// OldWorld (newworld=false, newclassic=false) stays NS_UNIT62_NOT_NEWWORLD.
	in = ready();
	in.newworld = false;
	assert(in.newclassic == false);
	assert(ns_unit62_decide(in) == NS_UNIT62_NOT_NEWWORLD);

	// When New Classic's boot .Disk claimed unit 62, unit62_handle != 0 wins over open drives.
	in = ready();
	in.newworld = false;
	in.newclassic = true;
	in.unit62_handle = 0x00123456;
	in.disk_driver_open = true;
	in.disk_volume_count = 1;
	assert(ns_unit62_decide(in) == NS_UNIT62_ALREADY_LIVE);
	assert(!ns_unit62_verdict_leaves_extfs_unbacked(NS_UNIT62_ALREADY_LIVE));

	// Fail closed if unit 62 is somehow empty on New Classic while .Disk is open.
	in = ready();
	in.newworld = false;
	in.newclassic = true;
	in.unit62_handle = 0;
	in.disk_driver_open = true;
	assert(ns_unit62_decide(in) == NS_UNIT62_REFUSE_DRIVES);
	assert(ns_unit62_verdict_leaves_extfs_unbacked(NS_UNIT62_REFUSE_DRIVES));

	in = ready();
	in.newworld = false;
	in.newclassic = true;
	assert(ns_unit62_decide(in) == NS_UNIT62_INSTALL);

	// #3737: Boot .Disk unit-62 claim predicate.
	assert(ns_unit62_use_boot_disk_refnum(true, true, 63, 0));
	assert(ns_unit62_use_boot_disk_refnum(true, true, 128, 0));
	assert(!ns_unit62_use_boot_disk_refnum(false, true, 128, 0));   // NewWorld/OldWorld unchanged
	assert(!ns_unit62_use_boot_disk_refnum(true, false, 128, 0));   // unreadable UTable
	assert(!ns_unit62_use_boot_disk_refnum(true, true, 62, 0));     // slot 62 absent
	assert(!ns_unit62_use_boot_disk_refnum(true, true, 0, 0));      // empty UTable
	assert(!ns_unit62_use_boot_disk_refnum(true, true, 128, 0x1000)); // slot 62 occupied

	// #3737: Idle-time InstallExtFS() admission predicate.
	// NewWorld admits whenever extfs_configured && boot_emitted (regardless of UTable).
	assert(ns_extfs_idle_install_admit(true, false, true, true, false, 0, 0));
	assert(!ns_extfs_idle_install_admit(true, false, false, true, true, 128, 0x1000));
	assert(!ns_extfs_idle_install_admit(true, false, true, false, true, 128, 0x1000));

	// New Classic requires unit 62 to be readable, in bounds, and non-zero.
	assert(ns_extfs_idle_install_admit(false, true, true, true, true, 63, 0x00123456));
	assert(!ns_extfs_idle_install_admit(false, true, false, true, true, 63, 0x00123456));
	assert(!ns_extfs_idle_install_admit(false, true, true, false, true, 63, 0x00123456));
	assert(!ns_extfs_idle_install_admit(false, true, true, true, false, 63, 0x00123456));
	assert(!ns_extfs_idle_install_admit(false, true, true, true, true, 62, 0x00123456));
	assert(!ns_extfs_idle_install_admit(false, true, true, true, true, 63, 0));

	// OldWorld never uses the idle-time hook (keeps .Sony accRun).
	assert(!ns_extfs_idle_install_admit(false, false, true, true, true, 128, 0x00123456));

	// Candidate-only scope: disabled/profile/policy opt-outs must stay on the old path;
	// unresolved system version must WAIT rather than letting Unix publish early.
	assert(ns_shared_owner_scope(false, true, true, true, true, true, 0x0922) == NS_SHARED_OWNER_OFF);
	assert(ns_shared_owner_scope(true, false, true, true, true, true, 0x0922) == NS_SHARED_OWNER_OFF);
	assert(ns_shared_owner_scope(true, true, false, true, true, true, 0x0922) == NS_SHARED_OWNER_OFF);
	assert(ns_shared_owner_scope(true, true, true, false, true, true, 0x0922) == NS_SHARED_OWNER_OFF);
	assert(ns_shared_owner_scope(true, true, true, true, false, true, 0x0922) == NS_SHARED_OWNER_OFF);
	assert(ns_shared_owner_scope(true, true, true, true, true, false, 0x0922) == NS_SHARED_OWNER_OFF);
	assert(ns_shared_owner_scope(true, true, true, true, true, true, 0) == NS_SHARED_OWNER_WAIT);
	assert(ns_shared_owner_scope(true, true, true, true, true, true, 0x0921) == NS_SHARED_OWNER_OFF);
	assert(ns_shared_owner_scope(true, true, true, true, true, true, 0x0922) == NS_SHARED_OWNER_VERIFIED);
	NsSharedOwnerRecord owner = {NS_SHARED_OWNER_WAIT, 7, 0x1000, 0x2000, 0x3000, -128};
	assert(ns_shared_owner_begin(owner, 7));
	assert(!ns_shared_owner_begin(owner, 7)); // nested idle cannot install again
	assert(!ns_shared_owner_finish(owner, 6, true)); // stale generation cannot publish
	assert(ns_shared_owner_finish(owner, 7, false)); // partial failure is terminal
	assert(!ns_shared_owner_begin(owner, 7));
	assert(!ns_shared_owner_finish(owner, 7, true));
	// FALLBACK (refused before guest mutation) is terminal for this generation too.
	owner = {NS_SHARED_OWNER_FALLBACK, 7, 0, 0, 0, 0};
	assert(!ns_shared_owner_begin(owner, 7));
	assert(!ns_shared_owner_finish(owner, 7, true));
	owner = {NS_SHARED_OWNER_WAIT, 8, 0x1000, 0x2000, 0x3000, -128};
	assert(ns_shared_owner_begin(owner, 8));
	assert(ns_shared_owner_finish(owner, 8, true));
	// #38: the owner matches at its recorded free unit, never at -63.
	assert(ns_shared_owner_matches(owner, 8, 0x1000, 0x2000, 0x3000, -128, true));
	assert(!ns_shared_owner_matches(owner, 8, 0x1000, 0x2000, 0x3000, -63, true));
	assert(!ns_shared_owner_matches(owner, 7, 0x1000, 0x2000, 0x3000, -128, true));
	assert(!ns_shared_owner_matches(owner, 8, 0x1004, 0x2000, 0x3000, -128, true));
	assert(!ns_shared_owner_matches(owner, 8, 0x1000, 0x2004, 0x3000, -128, true));
	assert(!ns_shared_owner_matches(owner, 8, 0x1000, 0x2000, 0x3004, -128, true));
	assert(!ns_shared_owner_matches(owner, 8, 0x1000, 0x2000, 0x3000, -95, true));
	assert(!ns_shared_owner_matches(owner, 8, 0x1000, 0x2000, 0x3000, -128, false));
	// A record naming unit 62 (or no unit) never matches, even against itself.
	owner.refnum = -63;
	assert(!ns_shared_owner_matches(owner, 8, 0x1000, 0x2000, 0x3000, -63, true));
	owner.refnum = 0;
	assert(!ns_shared_owner_matches(owner, 8, 0x1000, 0x2000, 0x3000, 0, true));
	assert(ns_shared_owner_refnum_ok(-1) && ns_shared_owner_refnum_ok(-128));
	assert(!ns_shared_owner_refnum_ok(-63) && !ns_shared_owner_refnum_ok(0) &&
	       !ns_shared_owner_refnum_ok(5));
	assert(ns_shared_owner_open_admit(true, 0, 0, -128, -128, true, true, true));
	assert(!ns_shared_owner_open_admit(true, 0, 0, -63, -63, true, true, true));
	assert(!ns_shared_owner_open_admit(true, 0, 0, -63, -128, true, true, true));
	assert(!ns_shared_owner_open_admit(false, 0, 0, -128, -128, true, true, true));
	assert(!ns_shared_owner_open_admit(true, -1, 0, -128, -128, true, true, true));
	assert(!ns_shared_owner_open_admit(true, 0, -1, -128, -128, true, true, true));
	assert(!ns_shared_owner_open_admit(true, 0, 0, -95, -128, true, true, true));
	assert(!ns_shared_owner_open_admit(true, 0, 0, -128, -128, false, true, true));
	assert(!ns_shared_owner_open_admit(true, 0, 0, -128, -128, true, false, true));
	assert(!ns_shared_owner_open_admit(true, 0, 0, -128, -128, true, true, false));

	printf("extfs_unit62_state_test: PASS\n");
	return 0;
}
