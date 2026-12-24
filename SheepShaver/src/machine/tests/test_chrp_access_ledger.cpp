#include "../../include/ns_chrp_access_ledger.h"
#include <stdio.h>

static unsigned checks, failures;
#define CHECK(x) do { ++checks; if (!(x)) { ++failures; fprintf(stderr,"FAIL line=%d %s\n",__LINE__,#x); } } while(0)
static NsChrpAccessEvent event(uint32_t ea=0x0020f078u) { NsChrpAccessEvent e={}; e.ea=ea; e.authenticated=1; return e; }
template <unsigned N> static bool same_structure(const NsChrpAccessLedger<N> &a,const NsChrpAccessLedger<N> &b) {
	return a.outcome==b.outcome && a.first_failure==b.first_failure && a.armed==b.armed &&
	       a.frozen==b.frozen && a.overflow==b.overflow && a.fetch_pending==b.fetch_pending &&
	       a.data_pending==b.data_pending && a.count==b.count && a.ifetch_attempts==b.ifetch_attempts &&
	       a.ifetch_results==b.ifetch_results && a.iexec_enters==b.iexec_enters &&
	       a.data_attempts==b.data_attempts && a.data_results==b.data_results;
}

int main() {
	{
		NsChrpAccessLedger<16> l; l.reset(NS_CHRP_ACCESS_ON);
		CHECK(l.arm(0x0020f078u,true,true));
		CHECK(l.ifetch_attempt(event())); CHECK(l.ifetch_result(event()));
		CHECK(l.instruction_enter(0x0020f078u));
		NsChrpAccessEvent d=event(0x00100000u); d.instruction_pc=0x0020f088u;
		CHECK(l.data_attempt(d)); d.backing=NS_CHRP_BACKING_NATMEM_DIRECT; d.pa_known=0;
		CHECK(l.data_result(d));
		CHECK(l.ifetch_attempt(event(0x0020f0b4u))); CHECK(l.ifetch_result(event(0x0020f0b4u)));
		CHECK(l.instruction_enter(0x0020f0b4u)); l.freeze(0x0020f0b4u);
		CHECK(l.frozen && l.outcome==NS_CHRP_ACCESS_CAPTURED);
		CHECK(l.ifetch_attempts==2 && l.ifetch_results==2 && l.iexec_enters==2);
		CHECK(l.data_attempts==1 && l.data_results==1 && !l.events[4].pa_known);
	}
	{
		NsChrpAccessLedger<8> l; l.reset(NS_CHRP_ACCESS_ON); CHECK(l.arm(0x0020f078u,true,true));
		CHECK(l.ifetch_attempt(event(0x0020f080u))); CHECK(l.ifetch_result(event(0x0020f080u)));
		CHECK(l.ifetch_attempt(event(0x0020f0b4u))); CHECK(l.ifetch_result(event(0x0020f0b4u)));
		CHECK(l.instruction_enter(0x0020f0b4u)); l.freeze(0x0020f0b4u); CHECK(l.outcome==NS_CHRP_ACCESS_CAPTURED);
		CHECK(l.iexec_enters==1 && !l.events[1].executed); // legal compile lookahead
	}
	{
		NsChrpAccessLedger<8> l; l.reset(NS_CHRP_ACCESS_ON); CHECK(l.arm(0x0020f078u,true,true));
		NsChrpAccessEvent raw=event(); raw.mapping_generation=77u; raw.authenticated=0; raw.fault=1;
		CHECK(l.ifetch_attempt(raw)); CHECK(l.ifetch_result(raw));
		CHECK(l.events[1].mapping_generation==77u && l.events[1].authority_token==0);
	}
	{
		/* Same EA may recur after a fresh/cache revalidation. Select the OLDER
		 * tuple first: an implementation that picks newest EA would fail here. */
		NsChrpAccessLedger<8> l; l.reset(NS_CHRP_ACCESS_ON); CHECK(l.arm(0x0020f078u,true,true));
		NsChrpAccessAuthorityRef first={11u,21u,31u,41u,0u};
		NsChrpAccessAuthorityRef second={12u,22u,32u,42u,1u};
		NsChrpAccessEvent a=event(); a.mapping_generation=41u;
		NsChrpAccessEvent b=event(); b.mapping_generation=42u;
		CHECK(l.ifetch_attempt(a)); CHECK(l.ifetch_result_authorized(a,first));
		CHECK(l.ifetch_attempt(b)); CHECK(l.ifetch_result_authorized(b,second));
		CHECK(l.instruction_enter_authorized(0x0020f078u,first));
		CHECK(l.events[1].executed && !l.events[3].executed);
		CHECK(l.events[1].mapping_generation==41u);
		CHECK(l.instruction_enter_authorized(0x0020f078u,second));
		CHECK(l.events[3].executed && l.events[5].authority_token==second.token);
	}
	{
		/* Each member of the authority tuple is independently binding. */
		const NsChrpAccessAuthorityRef retained={11u,21u,31u,41u,0u};
		const NsChrpAccessAuthorityRef forgeds[]={
			{12u,21u,31u,41u,0u}, {11u,22u,31u,41u,0u},
			{11u,21u,32u,41u,0u}, {11u,21u,31u,42u,0u},
			{11u,21u,31u,41u,1u}};
		for (unsigned i=0;i<sizeof(forgeds)/sizeof(forgeds[0]);++i) {
			NsChrpAccessLedger<8> on,off; on.reset(NS_CHRP_ACCESS_ON); off.reset(NS_CHRP_ACCESS_OFF);
			NsChrpAccessEvent e=event(); e.mapping_generation=41u;
			CHECK(on.arm(0x0020f078u,true,true) && off.arm(0x0020f078u,true,true));
			CHECK(on.ifetch_attempt(e) && off.ifetch_attempt(e));
			CHECK(on.ifetch_result_authorized(e,retained) && off.ifetch_result_authorized(e,retained));
			CHECK(!on.instruction_enter_authorized(0x0020f078u,forgeds[i]));
			CHECK(!off.instruction_enter_authorized(0x0020f078u,forgeds[i]));
			CHECK(on.first_failure==NS_CHRP_ACCESS_FAILURE_EXEC_IDENTITY);
			CHECK(same_structure(on,off));
		}
	}
	{
		NsChrpAccessLedger<8> l; l.reset(NS_CHRP_ACCESS_ON); CHECK(l.arm(0x0020f078u,true,true));
		NsChrpAccessAuthorityRef a={11u,21u,31u,41u,0u};
		NsChrpAccessEvent e=event(); e.mapping_generation=41u;
		CHECK(l.ifetch_attempt(e)); CHECK(l.ifetch_result_authorized(e,a));
		CHECK(l.ifetch_attempt(e)); CHECK(!l.ifetch_result_authorized(e,a));
		CHECK(l.first_failure==NS_CHRP_ACCESS_FAILURE_FETCH_IDENTITY);
	}
	{
		NsChrpAccessLedger<8> on,off; on.reset(NS_CHRP_ACCESS_ON); off.reset(NS_CHRP_ACCESS_OFF);
		NsChrpAccessAuthorityRef a={11u,21u,31u,41u,0u}; NsChrpAccessEvent e=event(); e.mapping_generation=41u;
		CHECK(on.arm(0x0020f078u,true,true) && off.arm(0x0020f078u,true,true));
		CHECK(on.ifetch_attempt(e) && off.ifetch_attempt(e));
		CHECK(on.ifetch_result_authorized(e,a) && off.ifetch_result_authorized(e,a));
		CHECK(on.instruction_enter_authorized(0x0020f078u,a) && off.instruction_enter_authorized(0x0020f078u,a));
		CHECK(same_structure(on,off) && on.detailed_count>0 && off.detailed_count==0);
	}
	{
		NsChrpAccessLedger<2> l; l.reset(NS_CHRP_ACCESS_ON); CHECK(l.arm(0x0020f078u,true,true));
		CHECK(l.ifetch_attempt(event())); CHECK(l.ifetch_result(event()));
		CHECK(!l.instruction_enter(0x0020f078u)); CHECK(l.overflow && l.outcome==NS_CHRP_ACCESS_INCOMPLETE);
	}
	{
		NsChrpAccessLedger<8> l; l.reset(NS_CHRP_ACCESS_ON); CHECK(l.arm(0x0020f078u,true,true));
		CHECK(!l.ifetch_result(event())); CHECK(l.outcome==NS_CHRP_ACCESS_INCOMPLETE);
	}
	{
		NsChrpAccessLedger<8> l; l.reset(NS_CHRP_ACCESS_ON); CHECK(l.arm(0x0020f078u,true,true));
		NsChrpAccessEvent failed=event(); failed.fault=1; failed.authenticated=0;
		CHECK(l.ifetch_attempt(failed)); CHECK(l.ifetch_result(failed));
		CHECK(!l.instruction_enter(0x0020f078u)); CHECK(l.outcome==NS_CHRP_ACCESS_INCOMPLETE);
		l.freeze(0x0020f0b4u); CHECK(l.frozen && l.outcome==NS_CHRP_ACCESS_INCOMPLETE);
		CHECK(l.first_failure==NS_CHRP_ACCESS_FAILURE_EXEC_WITHOUT_FETCH);
	}
	{
		NsChrpAccessLedger<8> l; l.reset(NS_CHRP_ACCESS_ON); CHECK(l.arm(0x0020f078u,true,true));
		CHECK(l.ifetch_attempt(event())); CHECK(l.ifetch_result(event()));
		NsChrpAccessEvent failed=event(); failed.fault=1; failed.authenticated=0;
		CHECK(l.ifetch_attempt(failed)); CHECK(l.ifetch_result(failed));
		CHECK(l.instruction_enter(0x0020f078u));
		CHECK(l.events[1].executed==1); CHECK(l.events[3].executed==0);
	}
	{
		NsChrpAccessLedger<8> l; l.reset(NS_CHRP_ACCESS_ON); CHECK(l.arm(0x0020f078u,true,true));
		CHECK(l.data_attempt(event())); l.freeze(0x0020f0b4u); CHECK(l.outcome==NS_CHRP_ACCESS_INCOMPLETE);
	}
	{
		NsChrpAccessLedger<8> on,off; on.reset(NS_CHRP_ACCESS_ON); off.reset(NS_CHRP_ACCESS_OFF);
		CHECK(on.arm(0x0020f078u,true,true)); CHECK(off.arm(0x0020f078u,true,true));
		CHECK(on.ifetch_attempt(event()) && off.ifetch_attempt(event()));
		CHECK(on.ifetch_result(event()) && off.ifetch_result(event()));
		CHECK(on.instruction_enter(0x0020f078u) && off.instruction_enter(0x0020f078u));
		CHECK(on.ifetch_attempt(event(0x0020f0b4u)) && off.ifetch_attempt(event(0x0020f0b4u)));
		CHECK(on.ifetch_result(event(0x0020f0b4u)) && off.ifetch_result(event(0x0020f0b4u)));
		CHECK(on.instruction_enter(0x0020f0b4u) && off.instruction_enter(0x0020f0b4u));
		on.freeze(0x0020f0b4u); off.freeze(0x0020f0b4u);
		CHECK(on.count==off.count && on.ifetch_attempts==off.ifetch_attempts && on.iexec_enters==off.iexec_enters);
		CHECK(on.detailed_count>0 && off.detailed_count==0);
		CHECK(off.events[0].ea==0 && off.events[0].pte0==0);
		CHECK(same_structure(on,off));
	}
	{
		NsChrpAccessLedger<8> on,off; on.reset(NS_CHRP_ACCESS_ON); off.reset(NS_CHRP_ACCESS_OFF);
		CHECK(on.arm(0x0020f078u,true,true)); CHECK(off.arm(0x0020f078u,true,true));
		CHECK(on.ifetch_attempt(event(0x0020f078u))); CHECK(off.ifetch_attempt(event(0x0020f078u)));
		CHECK(!on.ifetch_result(event(0x0020f07cu))); CHECK(!off.ifetch_result(event(0x0020f07cu)));
		CHECK(on.outcome==NS_CHRP_ACCESS_INCOMPLETE); CHECK(off.outcome==NS_CHRP_ACCESS_INCOMPLETE);
		CHECK(same_structure(on,off));
	}
	{
		NsChrpAccessLedger<8> on,off; on.reset(NS_CHRP_ACCESS_ON); off.reset(NS_CHRP_ACCESS_OFF);
		CHECK(on.arm(0x0020f078u,true,true)); CHECK(off.arm(0x0020f078u,true,true));
		CHECK(on.ifetch_attempt(event())); CHECK(off.ifetch_attempt(event()));
		NsChrpAccessEvent data=event(0x00100000u); data.instruction_pc=0x0020f088u; data.width=4;
		CHECK(!on.data_attempt(data)); CHECK(!off.data_attempt(data));
		CHECK(on.first_failure==NS_CHRP_ACCESS_FAILURE_FETCH_ORDER);
		CHECK(off.first_failure==NS_CHRP_ACCESS_FAILURE_FETCH_ORDER);
		CHECK(!on.ifetch_result(event())); CHECK(!off.ifetch_result(event()));
		CHECK(same_structure(on,off));
	}
	{
		NsChrpAccessLedger<8> l; l.reset(NS_CHRP_ACCESS_ON); CHECK(l.arm(0x0020f078u,true,true));
		NsChrpAccessEvent a=event(0x00100000u); a.instruction_pc=0x0020f088u; a.width=4;
		CHECK(l.data_attempt(a)); NsChrpAccessEvent b=a; b.ea+=4;
		CHECK(!l.data_result(b)); CHECK(l.outcome==NS_CHRP_ACCESS_INCOMPLETE); CHECK(l.data_pending);
		CHECK(l.first_failure==NS_CHRP_ACCESS_FAILURE_DATA_IDENTITY);
	}
	{
		NsChrpAccessLedger<8> empty; empty.reset(NS_CHRP_ACCESS_ON); CHECK(empty.arm(0x0020f078u,true,true));
		empty.freeze(0x0020f0b4u); CHECK(empty.outcome==NS_CHRP_ACCESS_INCOMPLETE);
		CHECK(empty.first_failure==NS_CHRP_ACCESS_FAILURE_RFI_BOUNDARY);
		NsChrpAccessLedger<8> wrong; wrong.reset(NS_CHRP_ACCESS_ON); CHECK(wrong.arm(0x0020f078u,true,true));
		CHECK(wrong.ifetch_attempt(event()) && wrong.ifetch_result(event()) && wrong.instruction_enter(0x0020f078u));
		wrong.freeze(0x0020f0b4u); CHECK(wrong.outcome==NS_CHRP_ACCESS_INCOMPLETE);
		CHECK(wrong.first_failure==NS_CHRP_ACCESS_FAILURE_RFI_BOUNDARY);
	}
	{
		NsChrpAccessLedger<8> on,off; on.reset(NS_CHRP_ACCESS_ON); off.reset(NS_CHRP_ACCESS_OFF);
		CHECK(on.arm(0x0020f078u,true,true)); CHECK(off.arm(0x0020f078u,true,true));
		NsChrpAccessEvent a=event(0x1000u); a.instruction_pc=0x0020f088u; a.width=4;
		CHECK(on.data_attempt(a)); CHECK(off.data_attempt(a)); NsChrpAccessEvent bad=a; bad.write=1;
		CHECK(!on.data_result(bad)); CHECK(!off.data_result(bad)); on.freeze(0x0020f0b4u); off.freeze(0x0020f0b4u);
		CHECK(same_structure(on,off));
	}
	{
		NsChrpAccessLedger<8> on,off; on.reset(NS_CHRP_ACCESS_ON); off.reset(NS_CHRP_ACCESS_OFF);
		CHECK(on.arm(0x0020f078u,true,true)); CHECK(off.arm(0x0020f078u,true,true));
		on.freeze(0x0020f0b4u); off.freeze(0x0020f0b4u); CHECK(same_structure(on,off));
	}
	{
		NsChrpAccessLedger<8> l; l.reset(NS_CHRP_ACCESS_DISABLED);
		CHECK(!l.arm(0x0020f078u,true,true)); CHECK(l.outcome==NS_CHRP_ACCESS_UNMEASURED);
	}
	printf("CHRP-ACCESS-LEDGER: %s checks=%u failures=%u\n",failures?"FAIL":"PASS",checks,failures);
	return failures?1:0;
}
