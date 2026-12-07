#ifndef NS_CHRP_TRANSITION_RECEIPT_H
#define NS_CHRP_TRANSITION_RECEIPT_H

/* #1516: a bounded, direct-register receipt for the v02.27 Trampoline
 * transition.  This deliberately has no guest-memory or MMU interface: it
 * records what the CPU handlers committed, then classifies the retained rows. */
#include <stdint.h>
#include <stdio.h>
#include <string>

enum NsChrpTransitionOutcome {
	NS_CHRP_TRANSITION_UNARMED, NS_CHRP_TRANSITION_INCOMPLETE,
	NS_CHRP_TRANSITION_DIVERGED, NS_CHRP_TRANSITION_MATCHED
};

struct NsChrpTransitionSnapshot {
	uint32_t pc, msr, srr0, srr1, sdr1, bat[16];
};
struct NsChrpTransitionBatRow { uint32_t pc, spr, value, bat[16]; };

struct NsChrpTransitionReceipt {
 bool armed, entry_seen, rfi_seen, rfi_committed, later_seen, duplicate, frozen;
	NsChrpTransitionOutcome outcome;
	NsChrpTransitionSnapshot entry, rfi_pre, rfi_post, later;
	NsChrpTransitionBatRow rows[16], out_of_phase;
	bool out_of_phase_seen;
	unsigned row_count;

	NsChrpTransitionReceipt() { reset(false); }
	void reset(bool is_armed) {
  armed=is_armed; entry_seen=rfi_seen=rfi_committed=later_seen=duplicate=frozen=false;
		outcome=is_armed ? NS_CHRP_TRANSITION_INCOMPLETE : NS_CHRP_TRANSITION_UNARMED;
		entry={}; rfi_pre={}; rfi_post={}; later={}; out_of_phase={}; out_of_phase_seen=false; row_count=0;
		for (unsigned i=0;i<16;++i) rows[i]={};
	}
	void mark_diverged() { if (armed) outcome=NS_CHRP_TRANSITION_DIVERGED; }
	void observe_entry(const NsChrpTransitionSnapshot &s) {
  if (!armed || frozen) return;
		if (entry_seen) { duplicate=true; mark_diverged(); return; }
		entry_seen=true; entry=s;
		if (s.pc != 0x0020f078u) mark_diverged();
	}
	void observe_rfi_pre(const NsChrpTransitionSnapshot &s) {
  if (!armed || frozen || !entry_seen) return;
	if (rfi_seen) { duplicate=true; mark_diverged(); return; }
	rfi_seen=true; rfi_pre=s;
		/* The row is retained even when this is the wrong instruction PC. */
	if (s.pc != 0x0020f0b4u || s.msr != 0x00002030u ||
		s.srr0 != 0x0020f0b8u || s.srr1 != 0x00003000u) mark_diverged();
	}
	void observe_rfi_post(const NsChrpTransitionSnapshot &s) {
  if (!armed || frozen || !rfi_seen) return;
  if (rfi_committed) { duplicate=true; mark_diverged(); return; }
  rfi_committed=true; rfi_post=s;
  /* Independent OEA rfi relation, not the handler's proposed output: SRR0 is
   * the target and EXC_RFI_MSR_MASK selects restored SRR1 bits. */
  const uint32_t expected_msr=(rfi_pre.srr1 & 0x0200ff77u) |
   (rfi_pre.msr & ~0x0200ff77u);
	if (s.pc != rfi_pre.srr0 || s.msr != expected_msr ||
		s.pc != 0x0020f0b8u || s.msr != 0x00003000u) mark_diverged();
	/* rfi changes PC/MSR, not the BAT image.  This establishes the predecessor
	 * for the first clear-write row as well as catching an unexpected side effect. */
	for (unsigned i=0;i<16;++i)
		if (s.bat[i] != rfi_pre.bat[i]) mark_diverged();
	}
	void observe_bat(const NsChrpTransitionSnapshot &s, uint32_t spr, uint32_t value) {
	if (!armed || frozen || !entry_seen) return;
	if (!rfi_committed) {
		/* Keep the first impossible write rather than erasing the evidence that
		 * made this transaction diverge.  It is separate from ordered BAT rows. */
		if (!out_of_phase_seen) {
			out_of_phase_seen=true; out_of_phase.pc=s.pc; out_of_phase.spr=spr; out_of_phase.value=value;
			for (unsigned i=0;i<16;++i) out_of_phase.bat[i]=s.bat[i];
		} else duplicate=true;
		mark_diverged(); return;
	}
		if (row_count >= 16u) { duplicate=true; mark_diverged(); return; }
		NsChrpTransitionBatRow &r=rows[row_count]; r.pc=s.pc; r.spr=spr; r.value=value;
		for (unsigned i=0;i<16;++i) r.bat[i]=s.bat[i];
		const unsigned n=row_count++;
  /* Authenticated QEMU/v02.27 opcode stream: DBAT low/high pairs first,
   * then IBAT low/high pairs. This is not the in-memory bat[] order. */
  static const uint32_t expected_spr[16] = {
   537u,536u,539u,538u,541u,540u,543u,542u,
   529u,528u,531u,530u,533u,532u,535u,534u };
  const unsigned slot = spr >= 528u && spr < 544u ? spr - 528u : 16u;
	if (s.pc != 0x0020f0bcu + 4u*n || spr != expected_spr[n] || value != 0u ||
		slot == 16u || s.bat[slot] != value)
		mark_diverged();
	{
		const uint32_t *previous = n ? rows[n-1].bat : rfi_post.bat;
		for (unsigned i=0;i<16;++i)
			if (i != slot && s.bat[i] != previous[i]) mark_diverged();
	}
	}
	void observe_later(const NsChrpTransitionSnapshot &s) {
  if (!armed || frozen || !entry_seen) return;
  later_seen=true; later=s; frozen=true;
		if (!rfi_seen || !rfi_committed || row_count != 16u) mark_diverged();
		else if (outcome != NS_CHRP_TRANSITION_DIVERGED) outcome=NS_CHRP_TRANSITION_MATCHED;
	}
	void finalize() {
	if (!armed || frozen || outcome==NS_CHRP_TRANSITION_MATCHED) return;
		/* No later authenticated witness names no departed PC; keep it incomplete. */
	if (outcome != NS_CHRP_TRANSITION_DIVERGED)
		outcome=NS_CHRP_TRANSITION_INCOMPLETE;
	frozen=true;
	}
};

static inline const char *NsChrpTransitionOutcomeName(NsChrpTransitionOutcome v) {
	return v==NS_CHRP_TRANSITION_UNARMED ? "UNARMED" :
		v==NS_CHRP_TRANSITION_INCOMPLETE ? "INCOMPLETE" :
		v==NS_CHRP_TRANSITION_DIVERGED ? "DIVERGED" : "MATCHED";
}

/* Shared by the live hook and its offline fixture: BAT rows intentionally omit
 * MSR/SRR/SDR1 because those fields are not sampled at the write seam. */
static inline std::string NsChrpTransitionRenderPacket(const NsChrpTransitionReceipt &r) {
	char b[128]; std::string out="[CHRP-TRANSITION] outcome=";
	out+=NsChrpTransitionOutcomeName(r.outcome); out+=" rows="; snprintf(b,sizeof b,"%u",r.row_count); out+=b;
	out+=" frozen="; snprintf(b,sizeof b,"%u",r.frozen ? 1u : 0u); out+=b;
	snprintf(b,sizeof b," observed={entry=%u,rfi_pre=%u,rfi_post=%u,later=%u,out_of_phase=%u}",
		r.entry_seen ? 1u : 0u, r.rfi_seen ? 1u : 0u, r.rfi_committed ? 1u : 0u,
		r.later_seen ? 1u : 0u, r.out_of_phase_seen ? 1u : 0u); out+=b;
	const NsChrpTransitionSnapshot *ss[]={&r.entry,&r.rfi_pre,&r.rfi_post,&r.later};
	const char *names[]={"entry","rfi_pre","rfi_post","later"};
	const bool present[]={r.entry_seen,r.rfi_seen,r.rfi_committed,r.later_seen};
	for(unsigned k=0;k<4;++k){ if (!present[k]) continue; snprintf(b,sizeof b," %s={pc=%08x,msr=%08x,srr0=%08x,srr1=%08x,sdr1=%08x,bat=",names[k],ss[k]->pc,ss[k]->msr,ss[k]->srr0,ss[k]->srr1,ss[k]->sdr1); out+=b; for(unsigned j=0;j<16;++j){snprintf(b,sizeof b,"%s%08x",j?",":"",ss[k]->bat[j]);out+=b;} out+="}"; }
	for(unsigned i=0;i<r.row_count;++i){snprintf(b,sizeof b," row%u={pc=%08x,spr=%u,value=%08x,bat=",i,r.rows[i].pc,r.rows[i].spr,r.rows[i].value);out+=b;for(unsigned j=0;j<16;++j){snprintf(b,sizeof b,"%s%08x",j?",":"",r.rows[i].bat[j]);out+=b;}out+="}";}
	if (r.out_of_phase_seen) { snprintf(b,sizeof b," out_of_phase={pc=%08x,spr=%u,value=%08x,bat=",r.out_of_phase.pc,r.out_of_phase.spr,r.out_of_phase.value); out+=b; for(unsigned j=0;j<16;++j){snprintf(b,sizeof b,"%s%08x",j?",":"",r.out_of_phase.bat[j]);out+=b;}out+="}"; }
	return out+="\n";
}

/* The production atexit owner and the subprocess fixture both use this exact
 * writer.  A packet is terminal only after finalize has set frozen=1. */
static inline void NsChrpTransitionWritePacket(const NsChrpTransitionReceipt &r, FILE *stream) {
	const std::string packet=NsChrpTransitionRenderPacket(r);
	fwrite(packet.data(), 1, packet.size(), stream);
	fflush(stream);
}
static inline void NsChrpTransitionFinalizeToStream(NsChrpTransitionReceipt *r, FILE *stream) {
	if (r && r->armed && !r->frozen) {
		r->finalize();
		NsChrpTransitionWritePacket(*r, stream);
	}
}
#endif
