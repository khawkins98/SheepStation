#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>

#ifdef MACHINE_PROFILE_STANDALONE_TEST
typedef uint32_t uint32;
typedef uint16_t uint16;
typedef int16_t int16;
#else
#include "sysdeps.h"
#endif
#include "rsrc_patches.h"
#include "ns_bootstack_resource_contract.h"

/* #1575: authenticate the one boot-3 instruction that OP_FIX_BOOTSTACK
 * replaces.  Literal 0 observes the legacy override; literal 1 substitutes
 * the original movea.l a1,a7 semantics.  Unset/malformed preserves the old
 * path without retaining guest register data. */
static NsBootStackResourceContract ns_bootstack_contract;
static int ns_bootstack_mode = -2;
static bool ns_bootstack_summary_registered;

static const char *ns_bootstack_failure_name(NsBootStackFailure f)
{
	switch (f) {
	case NS_BOOTSTACK_OK: return "NONE";
	case NS_BOOTSTACK_WRITER_MISSING: return "WRITER_MISSING";
	case NS_BOOTSTACK_WRITER_AMBIGUOUS: return "WRITER_AMBIGUOUS";
	case NS_BOOTSTACK_CONSUMER_IDENTITY: return "CONSUMER_IDENTITY";
	case NS_BOOTSTACK_NOT_POSTPUBLISH: return "NOT_POSTPUBLISH";
	case NS_BOOTSTACK_DUPLICATE_CONSUMER: return "DUPLICATE_CONSUMER";
	case NS_BOOTSTACK_EA_DIFFERENT: return "EA_DIFFERENT";
	case NS_BOOTSTACK_EA_UNMEASURED: return "EA_UNMEASURED";
	case NS_BOOTSTACK_BACKING_UNMEASURED: return "BACKING_UNMEASURED";
	case NS_BOOTSTACK_HANDLE_SLOT_READ_UNMEASURED: return "HANDLE_SLOT_UNMEASURED";
	}
	return "UNKNOWN";
}

static const char *ns_bootstack_handle_slot_name(NsBootStackHandleSlotJoin j)
{
	switch (j) {
	case NS_BOOTSTACK_HANDLE_SLOT_CONSUMER_BASE: return "CONSUMER_BASE";
	case NS_BOOTSTACK_HANDLE_SLOT_WRITER_BASE: return "WRITER_BASE";
	case NS_BOOTSTACK_HANDLE_SLOT_ELSEWHERE: return "ELSEWHERE";
	case NS_BOOTSTACK_HANDLE_SLOT_UNMEASURED: return "UNMEASURED";
	}
	return "UNMEASURED";
}

static const char *ns_bootstack_ea_join_name(NsBootStackEaJoin j)
{
	switch (j) {
	case NS_BOOTSTACK_EA_JOIN_SAME: return "SAME";
	case NS_BOOTSTACK_EA_JOIN_DIFFERENT: return "DIFFERENT";
	case NS_BOOTSTACK_EA_JOIN_UNMEASURED: return "UNMEASURED";
	}
	return "UNMEASURED";
}

static void ns_bootstack_summary(void)
{
	const NsBootStackReceipt &r = ns_bootstack_contract.receipt();
	fprintf(stderr,
	        "[BOOTSTACK-RSRC] SUMMARY mode=%d generation=%u site=%08x "
	        "resource_ea=%08x handle_ea=%08x match_offset=%08x header_size=%08x "
	        "ea_join=%s handle_slot=%s handle_value=%08x backing=UNMEASURED "
	        "original=%04x,%04x,%04x candidates=%u consumers=%u "
	        "pre_a1=%08x pre_a7=%08x post_a1=%08x post_a7=%08x "
	        "custody=%s first_failure=%s\n",
	        ns_bootstack_mode, r.generation, r.site, r.resource_ea, r.handle_ea, r.match_offset,
	        r.header_size, ns_bootstack_ea_join_name(r.ea_join),
	        ns_bootstack_handle_slot_name(r.handle_slot_join), r.handle_slot_value,
	        r.original[0], r.original[1],
	        r.original[2], r.candidates, r.consumers, r.pre_a1, r.pre_a7,
	        r.post_a1, r.post_a7, r.complete ? "COMPLETE" : "INCOMPLETE",
	        ns_bootstack_failure_name(r.first_failure));
}

static int ns_bootstack_mode_value(void)
{
	if (ns_bootstack_mode != -2) return ns_bootstack_mode;
	const char *e = getenv("NS_M18_BOOTSTACK_RESOURCE_MODE");
	ns_bootstack_mode = (int)NsBootStackParseMode(e);
	ns_bootstack_contract.set_mode((NsBootStackMode)ns_bootstack_mode);
	if (ns_bootstack_mode >= 0 && !ns_bootstack_summary_registered) {
		ns_bootstack_summary_registered = true;
		atexit(ns_bootstack_summary);
	}
	return ns_bootstack_mode;
}

void NsBootStackResourceWriter(uint32 type, int16 id, uint32 site,
	uint32 resource_ea, uint32 handle_ea, uint32 match_offset, uint32 header_size,
	uint16 original0, uint16 original1, uint16 original2)
{
	if (ns_bootstack_mode_value() < 0) return;
	ns_bootstack_contract.writer(type, id, site, resource_ea, handle_ea, match_offset, header_size,
	                                 original0, original1, original2);
	const NsBootStackReceipt &r = ns_bootstack_contract.receipt();
	if (r.candidates <= 2)
		fprintf(stderr, "[BOOTSTACK-RSRC] WRITER generation=%u site=%08x resource_ea=%08x handle_ea=%08x "
		        "match_offset=%08x header_size=%08x original=%04x,%04x,%04x candidates=%u first_failure=%s\n",
		        r.generation, site, resource_ea, handle_ea, match_offset, header_size,
		        original0, original1, original2, r.candidates,
		        ns_bootstack_failure_name(r.first_failure));
}

bool NsBootStackResourceObserve(uint32 fault_pc, uint16 opcode, bool postpublish)
{
	if (ns_bootstack_mode_value() < 0) return false;
	const bool accepted = ns_bootstack_contract.observe(fault_pc, opcode, postpublish);
	const NsBootStackReceipt &r = ns_bootstack_contract.receipt();
	fprintf(stderr, "[BOOTSTACK-RSRC] OBSERVE fault_pc=%08x opcode=%04x "
	        "postpublish=%u sample_eligible=%u treatment=REFUSE generation=%u ea_join=%s backing=UNMEASURED first_failure=%s\n",
	        fault_pc, opcode, postpublish ? 1u : 0u,
	        accepted ? 1u : 0u, r.generation,
	        ns_bootstack_ea_join_name(r.ea_join), ns_bootstack_failure_name(r.first_failure));
	return accepted;
}

uint32 NsBootStackResourceHandleAddress(void)
{
	return ns_bootstack_contract.handle_ea();
}

void NsBootStackResourceHandleSlot(bool measured, uint32 value, uint32 fault_pc)
{
	ns_bootstack_contract.handle_slot(measured, value, fault_pc);
	const NsBootStackReceipt &r = ns_bootstack_contract.receipt();
	fprintf(stderr, "[BOOTSTACK-RSRC] HANDLE-SLOT address=%08x measured=%u value=%08x "
	        "join=%s disposition=REFUSE first_failure=%s\n",
	        r.handle_ea, measured ? 1u : 0u, measured ? value : 0u,
	        ns_bootstack_handle_slot_name(r.handle_slot_join),
	        ns_bootstack_failure_name(r.first_failure));
}

int NsBootStackResourceEnter(uint32 resume_pc, uint32 a1, uint32 a7)
{
	if (ns_bootstack_mode_value() < 0) return -1;
	NsBootStackMode treatment = NS_BOOTSTACK_DISABLED;
	const bool accepted = ns_bootstack_contract.enter(resume_pc, a1, a7, &treatment);
	const NsBootStackReceipt &r = ns_bootstack_contract.receipt();
	fprintf(stderr, "[BOOTSTACK-RSRC] ENTER resume_pc=%08x pre_a1=%08x pre_a7=%08x "
	        "disposition=%s treatment=%d generation=%u first_failure=%s\n",
	        resume_pc, a1, a7, accepted ? "ACCEPT" : "REFUSE",
	        accepted ? (int)treatment : -1, r.generation,
	        ns_bootstack_failure_name(r.first_failure));
	return accepted ? (int)treatment : -1;
}

void NsBootStackResourceLeave(uint32 a1, uint32 a7)
{
	ns_bootstack_contract.leave(a1, a7);
	const NsBootStackReceipt &r = ns_bootstack_contract.receipt();
	fprintf(stderr, "[BOOTSTACK-RSRC] LEAVE generation=%u post_a1=%08x "
	        "post_a7=%08x event_complete=%u first_failure=%s\n",
	        r.generation, a1, a7, r.complete ? 1u : 0u,
	        ns_bootstack_failure_name(r.first_failure));
}


void NsBootStackResourceHandle(uint32 resume_pc, uint32 ram_base, uint32 ram_size,
	uint32 *a1, uint32 *a7)
{
	const int treatment = NsBootStackResourceEnter(resume_pc, *a1, *a7);
	NsBootStackApplyTreatment((NsBootStackMode)treatment, ram_base, ram_size, a1, a7);
	if (treatment >= 0)
		NsBootStackResourceLeave(*a1, *a7);
}
