#include "ijit_68k_owner_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const uint8_t kV0227Sha[32] = {
	0x0b,0xc7,0xa4,0xa4,0x43,0xa4,0x78,0x0c,0x4e,0x9f,0x13,0x56,0x13,0x01,0xd8,0x81,
	0x77,0x0e,0x03,0x66,0x84,0xa8,0xbb,0x55,0xdf,0xdc,0x1c,0xd7,0x54,0x6d,0x59,0xd8
};

static int site_index(uint32_t spc)
{
	static const uint32_t sites[16]={0x5036d88c,0x5036d900,0x5036d938,0x50377d58,
		0x5037005c,0x50370180,0x503701b8,0x5037018c,0x503701dc,0x50370208,
		0x50370228,0x50377d70,0x50377d74,0x50377d8c,0x5037782c,0x50370234};
	for(int i=0;i<16;++i) if(sites[i]==spc) return i;
	return -1;
}

static bool expects_pending(uint32_t spc)
{
	return spc==0x5036d900u||spc==0x5036d938u||spc==0x5037005cu||
		spc==0x503701b8u||spc==0x5037018cu||spc==0x503701dcu||
		spc==0x50370228u||spc==0x50377d58u||spc==0x50377d8cu;
}

static bool maintenance_isync(uint32_t pc,uint32_t opcode)
{
	return opcode==0x4c00012cu && ((pc>=0x6807782cu&&pc<0x68077de0u)||
		(pc>=0x680781acu&&pc<0x68078260u));
}

NsIjit68kOwnerRuntime::NsIjit68kOwnerRuntime() { configure(false, false); }

void NsIjit68kOwnerRuntime::configure(bool calibrate, bool exact_v0227)
{
	memset(&counters_, 0, sizeof counters_); memset(&pending_cpu_,0,sizeof pending_cpu_);
	edp_ = pending_pc_ = pending_opcode_ = 0;
	context_pc_=context_opcode_=context_reason_=0;
	pending_ = prior_cr1_so_ = false; source_hash_ = 2166136261u;
	verdict_ = calibrate && exact_v0227 ? CALIBRATING : OFF;
	owner_.reset(verdict_ == CALIBRATING);
}

bool ns_m18_ijit_owner_requested()
{
	const char *v = getenv("NS_M18_IJIT_OWNER");
	return v && strcmp(v, "calibrate") == 0;
}

bool NsIjit68kOwnerRuntime::force_exact(uint32_t pc, unsigned words) const
{
	if (!armed() || words == 0 || words > UINT32_MAX / 4u) return false;
	const uint64_t hi = (uint64_t)pc + words * 4u;
	static const uint32_t ranges[][2] = {
		{0x6806d88cu,0x6806d93cu}, {0x68070000u,0x68070238u},
		{0x6807782cu,0x68077de0u}, {0x680781acu,0x68078260u}
	};
	for (unsigned i = 0; i < 4; ++i)
		if (pc < ranges[i][1] && hi > ranges[i][0]) return true;
	return false;
}

bool NsIjit68kOwnerRuntime::event(uint32_t pc, uint32_t opcode, uint32_t edp,
	NsIjit68kOwner::RomEvent *out) const
{
	if (!out || edp == 0 || pc < 0x68000000u) return false;
	const uint32_t static_pc=pc-0x17d00000u;
	if (NsIjit68kOwner::admitted_site_opcode(static_pc) != opcode) return false;
	out->static_pc = static_pc; out->runtime_pc = pc;
	out->opcode = opcode; out->active_edp = edp; return true;
}

bool NsIjit68kOwnerRuntime::read(NsIjitOwnerRead32 fn, void *opaque,
	uint32_t ea, uint32_t *out)
{
	if (!fn || !out || !fn(opaque,ea,out)) { context_reason_=3; bump(counters_.read_faults); fail(false); return false; }
	return true;
}

void NsIjit68kOwnerRuntime::fail(bool successor)
{
	if (successor) bump(counters_.successor_faults);
	bump(counters_.rejected); verdict_ = INCONCLUSIVE; pending_ = false;
	if (!counters_.first_reject_reason) {
		counters_.first_reject_pc=context_pc_; counters_.first_reject_opcode=context_opcode_;
		counters_.first_reject_reason=context_reason_?context_reason_:(successor?2u:1u);
	}
}

bool NsIjit68kOwnerRuntime::bump(uint64_t &counter)
{
	if (counter==UINT64_MAX) { verdict_=INCONCLUSIVE; pending_=false; return false; }
	++counter; return true;
}

void NsIjit68kOwnerRuntime::missing_pending()
{
	if(!pending_) return;
	context_pc_=pending_pc_;context_opcode_=pending_opcode_;context_reason_=2;
	bump(counters_.pending_post_missing_or_wrong);pending_=false;verdict_=INCONCLUSIVE;
	if(!counters_.first_reject_reason) {
		counters_.first_reject_pc=context_pc_;counters_.first_reject_opcode=context_opcode_;
		counters_.first_reject_reason=2;
	}
}

void NsIjit68kOwnerRuntime::receipt()
{
	/* Completed synchronous transitions are not a bounded diagnostic-row buffer. */
	bump(counters_.receipts);
}

uint32_t NsIjit68kOwnerRuntime::digest_words(NsIjitOwnerRead32 fn, void *opaque,
	uint32_t lo, uint32_t hi, bool *ok)
{
	uint32_t h = 2166136261u; *ok = false;
	if ((lo & 3u) || (hi & 3u) || hi < lo || (hi-lo)/4u > 16384u) { fail(false); return 0; }
	for (uint32_t ea=lo; ea<hi; ea+=4) { uint32_t v=0; if (!read(fn,opaque,ea,&v)) return 0;
		for (int s=24;s>=0;s-=8) h=(h ^ ((v>>s)&0xffu))*16777619u; }
	*ok=true; return h;
}

void NsIjit68kOwnerRuntime::pre(uint32_t pc, uint32_t opcode,
	const NsIjitOwnerCpuView &cpu, NsIjitOwnerRead32 read32, void *opaque)
{
	(void)read32; (void)opaque;
	if (!armed() || !bump(counters_.pre_callbacks) || !bump(counters_.pre)) return;
	if(pending_) { missing_pending(); return; }
	context_pc_=pc;context_opcode_=opcode;context_reason_=1;
	if (pc < 0x68000000u) return;
	const uint32_t spc=pc-0x17d00000u;
	const uint32_t expected=NsIjit68kOwner::admitted_site_opcode(spc);
	const int si=site_index(spc);
	if(si>=0) { bump(counters_.modeled_site_pre); bump(counters_.site_pre[si]); }
	else bump(counters_.unmodeled_pre);
	/* d88c is shared by every FE05 selector.  Values other than 0x12 are not
	 * failed activation attempts and must not poison a later genuine candidate. */
	if (spc==0x5036d88cu) {
		bump(counters_.selector_compare);
		if(cpu.gpr[8]!=0x12u) { bump(counters_.selector_non12_ignored); return; }
		bump(counters_.selector12_candidate);
	}
	/* Reset/eviction/lazy-link bodies are not yet individually attributed.  An
	 * isync in either exact maintenance range retires every claim; retaining a
	 * possibly stale owner would be the dangerous false conclusion. */
	if (!expected) {
		if (maintenance_isync(pc,opcode)) {
			pending_=true; pending_pc_=pc; pending_opcode_=opcode; pending_cpu_=cpu;
			bump(counters_.pending_armed);
		}
		return;
	}
	NsIjit68kOwner::RomEvent e;
	if (spc==0x5036d88cu) {
		edp_=cpu.gpr[31]; owner_.reset(true);
		if (!owner_.admit_v0227(0x67d00000u,kV0227Sha,edp_)) { fail(false); return; }
	}
	uint32_t edp = edp_ ? edp_ : cpu.gpr[31];
	if (!event(pc,opcode,edp,&e)) { fail(false); return; }
	bool ok=false;
	switch (spc) {
	case 0x5036d88c: ok=owner_.activation_gate(e,cpu.gpr[8]); break;
	case 0x5036d900: case 0x5036d938: pending_=true; pending_pc_=pc;
		pending_opcode_=opcode; pending_cpu_=cpu; ok=true; break;
	case 0x50370180: ok=owner_.emission_start(e); break;
	case 0x503701b8: case 0x5037018c: case 0x503701dc:
	case 0x50370228: pending_=true; pending_pc_=pc; pending_opcode_=opcode;
		pending_cpu_=cpu; ok=true; break;
	case 0x50370208: ok=owner_.cache_publish(e); break;
	case 0x50377d70: ok=owner_.commit(e,cpu.gpr[4]); break;
	case 0x50377d74: ok=owner_.commit(e,cpu.gpr[24]); break;
	case 0x50377d8c: ok=owner_.commit(e,cpu.gpr[30]); break;
	case 0x5037782c: case 0x50370234:
		{
		const NsIjit68kOwner::AbortEventResult ar=owner_.abort_event(e);
		if(ar==NsIjit68kOwner::ABORT_EVENT_NONE) {
			if(spc==0x5037782c) bump(counters_.abort_none_7782c);
			else bump(counters_.abort_none_70234);
			return;
		}
		if(ar==NsIjit68kOwner::ABORT_EVENT_REJECTED) { fail(false); return; }
		if (ar==NsIjit68kOwner::ABORT_EVENT_7782C) bump(counters_.abort_7782c);
		else bump(counters_.abort_70234);
		if(!bump(counters_.accepted)) return; receipt(); return;
		}
	case 0x50377d58: pending_=true; pending_pc_=pc; ok=true; break;
	case 0x5037005c: pending_=true; pending_pc_=pc; ok=true; break;
	default: return;
	}
	if (!ok) { fail(false); return; } if(!bump(counters_.accepted)) return; receipt();
	if (spc==0x50377d8c || spc==0x5037005c || spc==0x50377d58) {
		pending_=true; pending_pc_=pc; pending_opcode_=opcode; pending_cpu_=cpu;
	}
	if(pending_&&pending_pc_==pc) bump(counters_.pending_armed);
}

void NsIjit68kOwnerRuntime::post(uint32_t prior, uint32_t successor,
	const NsIjitOwnerCpuView &cpu, NsIjitOwnerRead32 read32, void *opaque)
{
	if (!armed() || !bump(counters_.post_callbacks)) return;
	const uint32_t callback_spc=prior>=0x17d00000u?prior-0x17d00000u:0;
	if (!pending_ || pending_pc_!=prior) {
		if(pending_) missing_pending();
		else if(expects_pending(callback_spc)) {
			bump(counters_.pending_post_missing_or_wrong);verdict_=INCONCLUSIVE;
		}
		return;
	}
	if(!bump(counters_.post)||!bump(counters_.pending_post_matched)) return; pending_=false;
	context_pc_=prior;context_opcode_=pending_opcode_;context_reason_=2;
	const uint32_t spc=prior-0x17d00000u;
	uint32_t expected_successor=prior+4u;
	if(spc==0x50377d58u) expected_successor=0x68070000u;
	if(successor!=expected_successor) {
		/* The two close branches may only fall through.  Their taken target is the
		 * compiler abort path, never evidence of a completed interval. */
		bump(counters_.pending_post_missing_or_wrong); fail(true); return;
	}
	if (pending_opcode_==0x4c00012cu &&
		((prior>=0x6807782cu&&prior<0x68077de0u)||(prior>=0x680781acu&&prior<0x68078260u))) {
		owner_.full_reset(); if(!bump(counters_.accepted)) return; receipt(); return;
	}
	NsIjit68kOwner::RomEvent e;
	if (!event(prior,pending_opcode_,edp_,&e)) { fail(false); return; }
	if (spc==0x5036d900u) {
		uint32_t state=0; edp_=pending_cpu_.gpr[31]; e.active_edp=edp_;
		if (!read(read32,opaque,edp_+0x7a0u,&state)) return;
		prior_cr1_so_=(pending_cpu_.cr&0x01000000u)!=0;
		if(!owner_.activation_state(e,state,pending_cpu_.gpr[16])) { fail(false); return; }
	} else if (spc==0x5036d938u) {
		if(!owner_.activation_commit(e,!prior_cr1_so_&&(cpu.cr&0x01000000u))) { fail(false); return; }
	} else if (spc==0x5037005cu) {
		const uint64_t src=(uint64_t)cpu.gpr[24]+cpu.gpr[23];
		if (src>UINT32_MAX || !owner_.pass1(e,(uint32_t)src,cpu.gpr[27])) { fail(false); return; }
		source_hash_=(source_hash_^((cpu.gpr[27]>>8)&0xffu))*16777619u;
		source_hash_=(source_hash_^(cpu.gpr[27]&0xffu))*16777619u;
	} else if (spc==0x503701b8u) {
		const uint64_t src=(uint64_t)pending_cpu_.gpr[24]+pending_cpu_.gpr[23];
		if(src>UINT32_MAX||!owner_.source(e,(uint32_t)src,cpu.gpr[27],cpu.gpr[30])) { fail(false); return; }
	} else if (spc==0x5037018cu || spc==0x503701dcu) {
		if(!owner_.close(e,spc==0x5037018c?NsIjit68kOwner::NEXT_SOURCE:NsIjit68kOwner::TERMINAL_SOURCE,cpu.gpr[30])) { fail(false); return; }
	} else if (spc==0x50370228u) {
		if(!owner_.cache_publish(e)) { fail(false); return; }
	} else if (spc==0x50377d58u) {
		uint32_t table=0,slot=0,base=0,frontier=0,hard=0;
		if (!read(read32,opaque,edp_+0xb04,&table)||!read(read32,opaque,edp_+0xb30,&slot)||
			!read(read32,opaque,edp_+0xb08,&base)||!read(read32,opaque,edp_+0xb20,&frontier)||
			!read(read32,opaque,edp_+0xb0c,&hard)) return;
		if (!owner_.open(e,cpu.gpr[24],slot,table,table+32u,base,frontier,hard)) { fail(false); return; }
		source_hash_=2166136261u;
	} else if (spc==0x50377d8cu) {
		uint32_t slot_entry=0,slot_key=0,frontier=0,slot=0;
		if (!read(read32,opaque,edp_+0xb30,&slot)||!read(read32,opaque,slot+4,&slot_entry)||
			!read(read32,opaque,slot,&slot_key)||!read(read32,opaque,edp_+0xb20,&frontier)) return;
		if (!owner_.confirm_publication(slot_entry,slot_key,frontier)) { fail(false); return; }
		bool digest_ok=false; uint32_t block_hash=digest_words(read32,opaque,slot_entry,frontier,&digest_ok);
		if (!digest_ok || !owner_.seal(source_hash_,block_hash)) { fail(false); return; }
		if(!bump(counters_.sealed)) return;
	} else { fail(false); return; }
	if(!bump(counters_.accepted)) return; receipt();
}

void NsIjit68kOwnerRuntime::terminate()
{
	if(pending_) missing_pending();
	if (verdict_==CALIBRATING) verdict_=counters_.sealed ? COMPLETE : INCONCLUSIVE;
}
const char *NsIjit68kOwnerRuntime::summary() const
{
	switch(verdict_){case OFF:return "OFF";case CALIBRATING:return "CALIBRATING";
	case COMPLETE:return "COMPLETE";default:return "INCONCLUSIVE";}
}
