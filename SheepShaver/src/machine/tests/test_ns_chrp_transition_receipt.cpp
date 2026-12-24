#include "ns_chrp_transition_receipt.h"
#include <assert.h>
#include <fstream>
#include <stdio.h>
#include <string>

static NsChrpTransitionSnapshot snap(uint32_t pc) {
	NsChrpTransitionSnapshot s={}; s.pc=pc; return s;
}
static NsChrpTransitionSnapshot oracle_rfi_pre() {
	NsChrpTransitionSnapshot s=snap(0x20f0b4); s.msr=0x2030; s.srr0=0x20f0b8; s.srr1=0x3000;
	return s;
}

static std::string source(const char *path) {
	std::ifstream in(path); assert(in.good());
	return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

static void assert_after(const std::string &text, const char *first, const char *second) {
	const std::string::size_type a=text.find(first);
	const std::string::size_type b=a == std::string::npos ? a : text.find(second, a + 1);
	assert(a != std::string::npos && b != std::string::npos && a < b);
}
int main() {
	NsChrpTransitionReceipt r;
	r.reset(true); r.observe_entry(snap(0x20f078));
	r.observe_rfi_pre(oracle_rfi_pre());
	NsChrpTransitionSnapshot post=snap(0x20f0b8); post.msr=0x3000; r.observe_rfi_post(post);
	static const uint32_t oracle_spr[16]={537,536,539,538,541,540,543,542,529,528,531,530,533,532,535,534};
	for (unsigned i=0;i<16;++i) r.observe_bat(snap(0x20f0bc+4*i),oracle_spr[i],0);
	r.observe_later(snap(0x20f0fc)); assert(r.outcome==NS_CHRP_TRANSITION_MATCHED && r.frozen);
	const std::string packet=NsChrpTransitionRenderPacket(r);
	assert(packet.find("outcome=MATCHED rows=16 frozen=1") != std::string::npos);
	assert(packet.find("observed={entry=1,rfi_pre=1,rfi_post=1,later=1,out_of_phase=0}") != std::string::npos);
	assert(packet.find("row0={pc=0020f0bc,spr=537,value=00000000,bat=") != std::string::npos);
	assert(packet.find("row0={pc=0020f0bc,msr=") == std::string::npos);
	/* The oracle order is DBAT L/U first. The old array-order sequence must not pass. */
	NsChrpTransitionReceipt invented_order; invented_order.reset(true); invented_order.observe_entry(snap(0x20f078));
	invented_order.observe_rfi_pre(oracle_rfi_pre()); invented_order.observe_rfi_post(post);
	for (unsigned i=0;i<16;++i) invented_order.observe_bat(snap(0x20f0bc+4*i),528+i,0);
	invented_order.observe_later(snap(0x20f0fc)); assert(invented_order.outcome==NS_CHRP_TRANSITION_DIVERGED);
	NsChrpTransitionReceipt stale_bat; stale_bat.reset(true); stale_bat.observe_entry(snap(0x20f078));
	stale_bat.observe_rfi_pre(oracle_rfi_pre()); stale_bat.observe_rfi_post(post);
	NsChrpTransitionSnapshot bad_bat=snap(0x20f0bc); bad_bat.bat[9]=1;
	stale_bat.observe_bat(bad_bat,537,0); assert(stale_bat.outcome==NS_CHRP_TRANSITION_DIVERGED);
	NsChrpTransitionReceipt wrong_pc; wrong_pc.reset(true); wrong_pc.observe_entry(snap(0x20f078));
	wrong_pc.observe_rfi_pre(snap(0x20f0b0)); assert(wrong_pc.rfi_seen && wrong_pc.outcome==NS_CHRP_TRANSITION_DIVERGED);
	NsChrpTransitionReceipt nonzero; nonzero.reset(true); nonzero.observe_entry(snap(0x20f078)); nonzero.observe_rfi_pre(oracle_rfi_pre()); nonzero.observe_rfi_post(post);
	nonzero.observe_bat(snap(0x20f0bc),537,1); assert(nonzero.row_count==1 && nonzero.rows[0].value==1 && nonzero.outcome==NS_CHRP_TRANSITION_DIVERGED);
	NsChrpTransitionReceipt wrong_post; wrong_post.reset(true); wrong_post.observe_entry(snap(0x20f078));
	wrong_post.observe_rfi_pre(oracle_rfi_pre()); wrong_post.observe_rfi_post(snap(0x20f0bc));
	assert(wrong_post.outcome==NS_CHRP_TRANSITION_DIVERGED);
	NsChrpTransitionReceipt rfi_bat_side_effect; rfi_bat_side_effect.reset(true); rfi_bat_side_effect.observe_entry(snap(0x20f078));
	rfi_bat_side_effect.observe_rfi_pre(oracle_rfi_pre()); NsChrpTransitionSnapshot changed_bat=post; changed_bat.bat[11]=0xfeedfaceu;
	rfi_bat_side_effect.observe_rfi_post(changed_bat); assert(rfi_bat_side_effect.outcome==NS_CHRP_TRANSITION_DIVERGED);
	NsChrpTransitionReceipt self_consistent_wrong; self_consistent_wrong.reset(true); self_consistent_wrong.observe_entry(snap(0x20f078));
	NsChrpTransitionSnapshot altered=oracle_rfi_pre(); altered.srr0=0x20f0bc; altered.srr1=0x3030;
	self_consistent_wrong.observe_rfi_pre(altered); NsChrpTransitionSnapshot altered_post=snap(0x20f0bc); altered_post.msr=0x3030;
	self_consistent_wrong.observe_rfi_post(altered_post); assert(self_consistent_wrong.outcome==NS_CHRP_TRANSITION_DIVERGED);
	NsChrpTransitionReceipt collateral; collateral.reset(true); collateral.observe_entry(snap(0x20f078)); collateral.observe_rfi_pre(oracle_rfi_pre()); collateral.observe_rfi_post(post);
	NsChrpTransitionSnapshot first_collateral=snap(0x20f0bc); first_collateral.bat[3]=1;
	collateral.observe_bat(first_collateral,537,0); NsChrpTransitionSnapshot collateral_row=snap(0x20f0c0); collateral_row.bat[0]=1;
	collateral.observe_bat(collateral_row,536,0); assert(collateral.outcome==NS_CHRP_TRANSITION_DIVERGED);
	NsChrpTransitionReceipt out_of_phase; out_of_phase.reset(true); out_of_phase.observe_entry(snap(0x20f078));
	NsChrpTransitionSnapshot early_bat=snap(0x20f0bc); early_bat.bat[4]=0xcafebabeu;
	out_of_phase.observe_bat(early_bat,537,0); assert(out_of_phase.row_count==0 && out_of_phase.out_of_phase_seen && out_of_phase.out_of_phase.bat[4]==0xcafebabeu && out_of_phase.outcome==NS_CHRP_TRANSITION_DIVERGED);
	out_of_phase.finalize(); const std::string out_of_phase_packet=NsChrpTransitionRenderPacket(out_of_phase);
	assert(out_of_phase.frozen && out_of_phase_packet.find("out_of_phase={pc=0020f0bc,spr=537,value=00000000,bat=") != std::string::npos);
	assert(out_of_phase_packet.find("rfi_pre={") == std::string::npos && out_of_phase_packet.find("later={") == std::string::npos);
	NsChrpTransitionReceipt duplicate_post; duplicate_post.reset(true); duplicate_post.observe_entry(snap(0x20f078)); duplicate_post.observe_rfi_pre(oracle_rfi_pre());
	duplicate_post.observe_rfi_post(post); duplicate_post.observe_rfi_post(post); assert(duplicate_post.duplicate && duplicate_post.outcome==NS_CHRP_TRANSITION_DIVERGED);
	NsChrpTransitionReceipt later; later.reset(true); later.observe_entry(snap(0x20f078)); later.observe_later(snap(0x50300000));
	assert(later.later_seen && later.outcome==NS_CHRP_TRANSITION_DIVERGED);
	const unsigned frozen_rows=later.row_count; later.observe_bat(snap(0x20f0bc),537,0);
	assert(later.frozen && later.row_count==frozen_rows);
	NsChrpTransitionReceipt unknown; unknown.reset(true); unknown.observe_entry(snap(0x20f078)); unknown.finalize();
	assert(unknown.outcome==NS_CHRP_TRANSITION_INCOMPLETE);
	NsChrpTransitionReceipt off; off.reset(false); off.observe_entry(snap(0x20f078)); assert(off.outcome==NS_CHRP_TRANSITION_UNARMED);
	/* The receipt module alone cannot prove its live hooks remain on the actual
	 * interpreter seams.  These narrow source controls catch a future JIT inline
	 * of rfi/BAT that would otherwise silently bypass the observer. */
	const std::string cpu=source("../kpx_cpu/src/cpu/ppc/ppc-cpu.cpp");
	assert_after(cpu, "pc() = entry;", "ns_chrp_transition_entry_observe(regs_ptr())");
	const std::string execute=source("../kpx_cpu/src/cpu/ppc/ppc-execute.cpp");
	assert_after(execute, "regs().bat[spr - powerpc_registers::SPR_IBAT0U] = s;",
	             "ns_chrp_transition_bat_observe(regs_ptr(), spr, s)");
	assert_after(execute, "ns_chrp_transition_rfi_pre_observe(regs_ptr());", "ExcRfi(");
	assert_after(execute, "pc() = new_pc;", "ns_chrp_transition_rfi_post_observe(regs_ptr())");
	assert(cpu.find("NsChrpTransitionWritePacket(g_ns_chrp_transition, stderr)") != std::string::npos);
	assert(cpu.find("NsChrpTransitionFinalizeToStream(&g_ns_chrp_transition, stderr)") != std::string::npos);
	const std::string jit_alu=source("../kpx_cpu/src/cpu/jit/aarch64/ppc-jit-alu.cpp");
	const std::string jit_canon=source("../kpx_cpu/src/cpu/jit/aarch64/ppc-jit-canonical.cpp");
	assert(jit_alu.find("Unknown SPR (incl. SDR1/IBAT/DBAT): fall back") != std::string::npos);
	assert(jit_canon.find("Branches, rfi and isync are intentionally absent.") != std::string::npos);
	puts("PASS chrp transition receipt: matched/diverged/incomplete/off and live-seam controls");
}
