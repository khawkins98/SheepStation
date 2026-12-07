#include "ijit_68k_owner_runtime.h"
#include <assert.h>
#include <map>

struct Memory { std::map<uint32_t,uint32_t> words; bool fault; };
static bool read32(void *opaque,uint32_t ea,uint32_t *out)
{
	Memory *m=(Memory*)opaque; if(m->fault) return false;
	std::map<uint32_t,uint32_t>::const_iterator i=m->words.find(ea);
	if(i==m->words.end()) return false; *out=i->second; return true;
}
static void step(NsIjit68kOwnerRuntime &r,uint32_t pc,NsIjitOwnerCpuView &c,
	Memory &m,uint32_t successor=0)
{
	const uint32_t spc=pc-0x17d00000u;
	r.pre(pc,NsIjit68kOwner::admitted_site_opcode(spc),c,read32,&m);
	r.post(pc,successor?successor:pc+4u,c,read32,&m);
}
static void activation(NsIjit68kOwnerRuntime &r,NsIjitOwnerCpuView &c,Memory &m)
{
	c.gpr[31]=0x10000;c.gpr[8]=0x12;step(r,0x6806d88c,c,m);
	c.gpr[16]=1;c.cr=0;step(r,0x6806d900,c,m);
	c.cr=0x01000000;step(r,0x6806d938,c,m);
}
static void prepare_memory(Memory &m)
{
	m.fault=false; const uint32_t e=0x10000;
	m.words[e+0x7a0]=3;m.words[e+0xb04]=0x7000;m.words[e+0xb30]=0x7000;
	m.words[e+0xb08]=0x8000;m.words[e+0xb20]=0x8000;m.words[e+0xb0c]=0x9000;
	m.words[0x7000]=0x3002;m.words[0x7004]=0x8000;
	for(uint32_t p=0x8000;p<0x8080;p+=4)m.words[p]=p;
}
static void complete(NsIjit68kOwnerRuntime &r,NsIjitOwnerCpuView &c,Memory &m,bool bad_cache=false)
{
	activation(r,c,m);c.gpr[24]=0x3002;step(r,0x68077d58,c,m,0x68070000);
	c.gpr[24]=0x3000;c.gpr[23]=0;c.gpr[27]=0; /* load lands after PRE */
	r.pre(0x6807005c,0x7f78baae,c,read32,&m);c.gpr[27]=0x4e71;
	r.post(0x6807005c,0x68070060,c,read32,&m);
	c.gpr[23]=2;c.gpr[27]=0x4e75;step(r,0x6807005c,c,m);
	step(r,0x68070180,c,m);
	c.gpr[23]=0;c.gpr[27]=0x4e71;c.gpr[30]=0x800c;step(r,0x680701b8,c,m);
	c.gpr[30]=0x803c;step(r,0x6807018c,c,m);
	c.gpr[23]=2;c.gpr[27]=0x4e75;c.gpr[30]=0x804c;step(r,0x680701b8,c,m);
	c.gpr[30]=0x807c;step(r,0x680701dc,c,m);
	step(r,0x68070208,c,m);step(r,0x68070228,c,m,bad_cache?0x68070230:0);
	c.gpr[4]=0x8000;step(r,0x68077d70,c,m);
	c.gpr[24]=0x3002;step(r,0x68077d74,c,m);
	c.gpr[30]=0x8080;m.words[0x10000+0xb20]=0x8080;step(r,0x68077d8c,c,m);
}
int main()
{
	NsIjitOwnerCpuView c={};Memory m;prepare_memory(m);
	NsIjit68kOwnerRuntime off;off.configure(false,true);
	assert(!off.armed()&&!off.force_exact(0x68070000,1)&&off.counters().pre==0);
	NsIjit68kOwnerRuntime wrong;wrong.configure(true,false);assert(wrong.verdict()==NsIjit68kOwnerRuntime::OFF);
	NsIjit68kOwnerRuntime coverage;coverage.configure(true,true);c.gpr[31]=0x10000;
	const uint32_t selectors[]={0x14,0x17,0};
	for(unsigned i=0;i<3;++i) { c.gpr[8]=selectors[i];step(coverage,0x6806d88c,c,m); }
	assert(coverage.counters().pre_callbacks==3&&coverage.counters().post_callbacks==3&&
		coverage.counters().selector_non12_ignored==3&&coverage.counters().selector12_candidate==0&&
		coverage.counters().pending_armed==0&&coverage.counters().accepted==0);
	coverage.pre(0x68070004,0,c,read32,&m);coverage.post(0x68070004,0x68070008,c,read32,&m);
	assert(coverage.counters().unmodeled_pre==1&&coverage.counters().post_callbacks==4);
	activation(coverage,c,m);
	assert(coverage.counters().selector12_candidate==1&&coverage.counters().pending_armed==2&&
		coverage.counters().pending_post_matched==2);
	coverage.post(0x6807005c,0x68070060,c,read32,&m);
	assert(coverage.counters().pending_post_missing_or_wrong==1);
	NsIjit68kOwnerRuntime missing_maint;missing_maint.configure(true,true);
	missing_maint.pre(0x680781ac,0x4c00012c,c,read32,&m);
	assert(missing_maint.counters().pending_armed==1);
	missing_maint.terminate();
	assert(missing_maint.verdict()==NsIjit68kOwnerRuntime::INCONCLUSIVE&&
		missing_maint.counters().pending_post_missing_or_wrong==1);
	NsIjit68kOwnerRuntime r;r.configure(true,true);
	assert(r.force_exact(0x6806d880,4)&&r.force_exact(0x68070000,1)&&
		r.force_exact(0x6807782c,1)&&r.force_exact(0x680781ac,1));
	assert(!r.force_exact(0x50370000,1));
	/* Static fixtures are metadata only and must never drive a live hook. */
	r.pre(0x5036d88c,0x2b880012,c,read32,&m); assert(r.counters().pre==1);
	c.gpr[31]=0x10000;
	for(unsigned i=0;i<3;++i) { c.gpr[8]=selectors[i];step(r,0x6806d88c,c,m); }
	assert(r.verdict()==NsIjit68kOwnerRuntime::CALIBRATING&&r.counters().rejected==0);
	complete(r,c,m);
	assert(r.verdict()==NsIjit68kOwnerRuntime::CALIBRATING&&r.counters().sealed==1&&
		r.owner().block_count()==1&&r.counters().lost==0);
	r.pre(0x680781ac,0x4c00012c,c,read32,&m);
	assert(r.owner().block_count()==1);
	r.post(0x680781ac,0x680781b0,c,read32,&m);
	assert(r.owner().block_count()==0);
	r.terminate(); assert(r.verdict()==NsIjit68kOwnerRuntime::COMPLETE);

	prepare_memory(m);c=NsIjitOwnerCpuView();NsIjit68kOwnerRuntime bad_successor;
	bad_successor.configure(true,true);activation(bad_successor,c,m);c.gpr[24]=0x3002;
	step(bad_successor,0x68077d58,c,m,0x68070004);
	assert(bad_successor.verdict()==NsIjit68kOwnerRuntime::INCONCLUSIVE&&
		bad_successor.counters().successor_faults==1);
	prepare_memory(m);c=NsIjitOwnerCpuView();NsIjit68kOwnerRuntime fault;fault.configure(true,true);
	activation(fault,c,m);m.fault=true;c.gpr[24]=0x3002;step(fault,0x68077d58,c,m,0x68070000);
	assert(fault.verdict()==NsIjit68kOwnerRuntime::INCONCLUSIVE&&fault.counters().read_faults==1);
	prepare_memory(m);c=NsIjitOwnerCpuView();NsIjit68kOwnerRuntime taken;taken.configure(true,true);
	activation(taken,c,m);c.gpr[24]=0x3002;step(taken,0x68077d58,c,m,0x68070000);
	c.gpr[24]=0x3000;c.gpr[27]=0x4e71;step(taken,0x6807005c,c,m);step(taken,0x68070180,c,m);
	c.gpr[30]=0x800c;step(taken,0x680701b8,c,m);c.gpr[30]=0x803c;
	step(taken,0x6807018c,c,m,0x68070234);
	assert(taken.verdict()==NsIjit68kOwnerRuntime::INCONCLUSIVE&&taken.counters().successor_faults==1);
	prepare_memory(m);c=NsIjitOwnerCpuView();NsIjit68kOwnerRuntime bad_activation;
	bad_activation.configure(true,true);c.gpr[31]=0x10000;c.gpr[8]=0x12;
	step(bad_activation,0x6806d88c,c,m);c.gpr[16]=1;c.cr=0;
	step(bad_activation,0x6806d900,c,m);step(bad_activation,0x6806d938,c,m);
	assert(bad_activation.verdict()==NsIjit68kOwnerRuntime::INCONCLUSIVE);
	prepare_memory(m);c=NsIjitOwnerCpuView();NsIjit68kOwnerRuntime bad_cache;
	bad_cache.configure(true,true);complete(bad_cache,c,m,true);
	assert(bad_cache.verdict()==NsIjit68kOwnerRuntime::INCONCLUSIVE&&
		bad_cache.counters().successor_faults==1);
	NsIjit68kOwnerRuntime term;term.configure(true,true);term.terminate();
	assert(term.verdict()==NsIjit68kOwnerRuntime::INCONCLUSIVE);
	prepare_memory(m);c=NsIjitOwnerCpuView();NsIjit68kOwnerRuntime long_run;
	long_run.configure(true,true);activation(long_run,c,m);
	for(unsigned i=0;i<1100;++i) {
		long_run.pre(0x680781ac,0x4c00012c,c,read32,&m);
		long_run.post(0x680781ac,0x680781b0,c,read32,&m);
	}
	assert(long_run.verdict()==NsIjit68kOwnerRuntime::CALIBRATING&&long_run.armed()&&
		long_run.counters().receipts>1024&&long_run.counters().lost==0);
	prepare_memory(m);c=NsIjitOwnerCpuView();NsIjit68kOwnerRuntime recover_abort;
	recover_abort.configure(true,true);c.gpr[31]=0x10000;
	recover_abort.pre(0x6807782c,0xab78fffe,c,read32,&m);
	assert(recover_abort.counters().abort_7782c==0&&recover_abort.counters().rejected==0&&
		recover_abort.counters().abort_none_7782c==1&&
		recover_abort.verdict()==NsIjit68kOwnerRuntime::CALIBRATING);
	activation(recover_abort,c,m);c.gpr[24]=0x3002;
	step(recover_abort,0x68077d58,c,m,0x68070000);
	recover_abort.pre(0x6807782c,0xab78fffe,c,read32,&m);
	step(recover_abort,0x68077d58,c,m,0x68070000);
	recover_abort.pre(0x68070234,0xa0bf0b36,c,read32,&m);
	assert(recover_abort.verdict()==NsIjit68kOwnerRuntime::CALIBRATING&&
		recover_abort.counters().abort_7782c==1&&recover_abort.counters().abort_70234==1&&
		recover_abort.counters().rejected==0);
	prepare_memory(m);c=NsIjitOwnerCpuView();complete(recover_abort,c,m);
	assert(recover_abort.verdict()==NsIjit68kOwnerRuntime::CALIBRATING&&
		recover_abort.counters().sealed==1);
	for(unsigned i=0;i<16;++i) assert(recover_abort.counters().site_pre[i]>0);
	recover_abort.pre(0x680781ac,0x4c00012c,c,read32,&m);
	recover_abort.terminate();
	assert(recover_abort.verdict()==NsIjit68kOwnerRuntime::INCONCLUSIVE&&
		recover_abort.counters().pending_post_missing_or_wrong==1);
	return 0;
}
