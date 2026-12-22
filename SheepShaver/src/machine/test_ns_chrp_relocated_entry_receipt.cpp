#include "ns_chrp_relocated_entry_receipt.h"

#include <assert.h>
#include <stdio.h>
#include <string>
#include <map>
#include <fstream>

static std::string source(const char *path)
{
	std::ifstream in(path); assert(in.good());
	return std::string((std::istreambuf_iterator<char>(in)),std::istreambuf_iterator<char>());
}

static void assert_order(const std::string &s, const char *a, const char *b)
{
	const std::string::size_type first=s.find(a);
	const std::string::size_type second=first==std::string::npos ? first : s.find(b,first+1);
	assert(first!=std::string::npos && second!=std::string::npos && first<second);
}

static uint32_t read_word(uint32_t addr, void *opaque)
{
	std::map<uint32_t,uint32_t> &words = *static_cast<std::map<uint32_t,uint32_t> *>(opaque);
	return words[addr];
}

static NsChrpRelocatedEntryTuple tuple(uint32_t pc, unsigned lane,
                                       bool r4_valid, bool r9_valid)
{
	NsChrpRelocatedEntryTuple v = {};
	v.pc = pc;
	v.r4 = 0x00123400u;
	v.r9 = 0x00123500u;
	v.staging_base = 0x00c00000u;
	v.expected_pc = 0x00f10000u;
	v.lane = lane;
	v.r4_valid = r4_valid;
	v.r9_valid = r9_valid;
	return v;
}

int main()
{
	std::map<uint32_t,uint32_t> words;
	words[0x00123400u]=1; words[0x00123410u]=0x1000u;
	words[0x00123500u]=0x00c00000u; words[0x00123504u]=0x10u;
	words[0x00123508u]=0x20u; words[0x00123570u]=0x486e666fu;
	NsChrpRelocatedEntryController on;
	on.reset(NS_CHRP_RELOCATED_ON,false);
	assert(on.observe(0x00f10000u,0x00123400u,0x00123500u,0x00c00000u,
	       0x00f10000u,1,0x10000000u,read_word,&words));
	assert(on.read_count==6 && on.receipt.outcome()==NS_CHRP_RELOCATED_MATCHED);
	assert(!on.observe(0x00f10000u,0x00123400u,0x00123500u,0x00c00000u,
	       0x00f10000u,1,0x10000000u,read_word,&words));
	assert(on.read_count==6 && on.receipt.duplicate_count==1);

	NsChrpRelocatedEntryController off;
	off.reset(NS_CHRP_RELOCATED_OFF,false);
	assert(off.observe(0x00f10000u,0xdeadbeefu,0xfeedfaceu,0x00c00000u,
	       0x00f10000u,2,0x10000000u,read_word,&words));
	assert(!off.observe(0x00f10000u,0,0,0x00c00000u,
	       0x00f10000u,2,0x10000000u,read_word,&words));
	assert(off.read_count==0 && off.off_observed && !off.receipt.observed);

	NsChrpRelocatedEntryController unsupported_controller;
	unsupported_controller.reset(NS_CHRP_RELOCATED_OFF,true);
	assert(!unsupported_controller.observe(0x00f10000u,0,0,0x00c00000u,
	       0x00f10000u,0,0x10000000u,read_word,&words));
	assert(!unsupported_controller.off_observed && unsupported_controller.read_count==0);

	NsChrpRelocatedEntryReceipt matched;
	matched.reset(false);
	matched.observe(tuple(0x00f10000u, 1, true, true));
	assert(matched.outcome() == NS_CHRP_RELOCATED_MATCHED);
	const std::string matched_packet = NsChrpRelocatedEntryRender(matched);
	assert(matched_packet.find("outcome=MATCHED frozen=1 observed=1 duplicate_count=0") != std::string::npos);
	assert(matched_packet.find("first={observed=1,pc=00f10000,lane=LEGACY_NATIVE_JIT") != std::string::npos);
	assert(matched_packet.find("duplicate={observed=0}") != std::string::npos);

	NsChrpRelocatedEntryReceipt invalid;
	invalid.reset(false);
	invalid.observe(tuple(0x00f10000u, 2, false, true));
	assert(invalid.outcome() == NS_CHRP_RELOCATED_DIVERGED);
	const std::string invalid_packet = NsChrpRelocatedEntryRender(invalid);
	assert(invalid_packet.find("r4_valid=0") != std::string::npos);
	assert(invalid_packet.find("r9_valid=1") != std::string::npos);

	NsChrpRelocatedEntryReceipt duplicate;
	duplicate.reset(false);
	const NsChrpRelocatedEntryTuple first = tuple(0x00f10000u, 2, true, true);
	duplicate.observe(first);
	NsChrpRelocatedEntryTuple second = tuple(0x00f10004u, 2, true, true);
	second.r4 = 0xdeadbeefu;
	duplicate.observe(second);
	duplicate.observe(tuple(0x00f10008u, 2, true, true));
	assert(duplicate.outcome() == NS_CHRP_RELOCATED_DIVERGED);
	assert(duplicate.duplicate_count == 2);
	assert(duplicate.first.pc == first.pc && duplicate.first.r4 == first.r4);
	assert(duplicate.duplicate.pc == second.pc && duplicate.duplicate.r4 == second.r4);
	const std::string duplicate_packet = NsChrpRelocatedEntryRender(duplicate);
	assert(duplicate_packet.find("duplicate_count=2") != std::string::npos);
	assert(duplicate_packet.find("duplicate={observed=1,pc=00f10004") != std::string::npos);
	assert(duplicate_packet.find("deadbeef") != std::string::npos);

	NsChrpRelocatedEntryReceipt missing;
	missing.reset(false);
	assert(missing.outcome() == NS_CHRP_RELOCATED_INCOMPLETE);
	assert(NsChrpRelocatedEntryRender(missing).find("observed=0") != std::string::npos);
	assert(NsChrpRelocatedEntryRender(missing).find("first={observed=0}") != std::string::npos);

	NsChrpRelocatedEntryReceipt unsupported;
	unsupported.reset(true);
	assert(unsupported.outcome() == NS_CHRP_RELOCATED_INCOMPLETE);
	unsupported.observe(tuple(0x00f10000u, 0, true, true));
	assert(unsupported.outcome() == NS_CHRP_RELOCATED_DIVERGED);
	assert(NsChrpRelocatedEntryRender(unsupported).find("unsupported_lane=1") != std::string::npos);

	/* The pure controller proves state behavior. The cached source join remains
	 * in execute(); legacy JIT is emitted at the post-poll/pre-RA chain entry so
	 * both ABI-dispatched and directly chained arrivals cross the same call. */
	const std::string cpu=source("../kpx_cpu/src/cpu/ppc/ppc-cpu.cpp");
	assert(cpu.find("ns_chrp_relocated_entry_observe((uint32_t)jit_block_start_pc,")==std::string::npos);
	assert_order(cpu,"ns_chrp_relocated_entry_observe((uint32_t)bi->pc,",
	             "ns_m18_capture_trampoline_hwinfo((uint32_t)bi->pc,");
	assert_order(cpu,"ns_chrp_relocated_entry_observe((uint32_t)bi->pc,",
	             "bi->di[k].execute(this, bi->di[k].opcode);");
	const std::string jit=source("../kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp");
	assert_order(jit,"emit_entry_spcflags_poll(jit, pc);",
	             "emit_chrp_relocated_entry_observer(jit, pc);");
	assert_order(jit,"emit_chrp_relocated_entry_observer(jit, pc);",
	             "/* Only the two configured semantic boundary blocks pay for this call.");
	assert(jit.find("strcmp(e, \"1\") == 0 || strcmp(e, \"0\") == 0")!=std::string::npos);
	assert_order(jit,"a64_ldr_w_imm(jit.emit, 1, RSTATE, PPCR_GPR(4));",
	             "a64_ldr_w_imm(jit.emit, 2, RSTATE, PPCR_GPR(9));");
	const std::string glue=source("../kpx_cpu/sheepshaver_glue.cpp");
	const std::string::size_type functional=glue.find("void ns_m18_capture_trampoline_hwinfo");
	assert(functional!=std::string::npos);
	const std::string::size_type functional_end=glue.find("static void ns_m18_processor_info_publish",functional);
	assert(functional_end!=std::string::npos);
	assert(glue.substr(functional,functional_end-functional).find(
	       "ns_chrp_transition_later_from_glue();")==std::string::npos);

	puts("PASS CHRP relocated entry receipt: matched/diverged/incomplete and immutable duplicate evidence");
}
