/* Real source-extracted adapter plus real helper; fixtures are not guest claims. */
#include "guest_data_mmu_live.hpp"
static unsigned ns_test_private_reads;
static bool pml_available=true;
static int ns_test_pml_capture(paged_mmu_arch_state_t *);
#ifndef NS_TYPED_HELPER_SOURCE
#define NS_TYPED_HELPER_SOURCE "../../kpx_cpu/guest_data_mmu_live.cpp"
#endif
#include NS_TYPED_HELPER_SOURCE
#include <assert.h>
#include <string>
#include <time.h>
#include <unistd.h>
#include <vector>
#include <errno.h>
#include <sstream>
using namespace newsheep::nkdr;
using namespace newsheep::nkdr::internal;
using namespace newsheep::nkdr::copy_entry_observation;
static unsigned checks, captures, mutate_at, mutate_kind;
static bool cpu_available=true;
static GuestDataMmuCpuSnapshot cpu;
alignas(8) static uint8_t ram[0x20000], rom_bytes[0x1000];
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAILED %d %s\n",__LINE__,#x); abort(); } ++checks; } while(0)
namespace newsheep { namespace nkdr { namespace internal {
bool guest_data_mmu_live_capture_cpu_snapshot(GuestDataMmuCpuSnapshot *out) {
	++captures;
	if (captures==mutate_at) switch(mutate_kind) {
	case 0: ram[0x1003]^=1; break;
	case 1: cpu.state.sr[0]^=1; break;
	case 2: ++cpu.owner_cookie; break;
	case 3: ++cpu.scope_serial; break;
	case 4: ++cpu.pc; break;
	case 5: pml_live_notify_sr(0,1); break;
	case 6: ++g_geometry.generation; break; // serialized fixture change, not a racing reset
	case 7: cpu_available=false; break;
	case 8: pml_available=false; break;
	case 9: ram[0x86]^=0x10; break; // PTE remap without generation change
	}
	if (!cpu_available) return false; *out=cpu; return true;
}
}}}
static int ns_test_pml_capture(paged_mmu_arch_state_t *out) { return pml_available ? pml_live_try_arch_state(out) : 0; }
typedef uint32_t uint32; typedef uint64_t uint64;
struct powerpc_registers { uint32_t gpr[32], pc, lr, ctr, msr, sdr1, sr[16], bat[16], sprg[4]; };
static uint32_t ROMBase=0x50000000, ROM_SIZE=0x100000, RAMBase=0, RAMSize=0x2000000;
extern "C" { volatile uint32_t ns_m18_vm_shadow_active_flag=0; } static uintptr_t ns_m18_natmem_emu_base=0;
static unsigned old_reads;
static bool RomCompatIsV0227() { return true; }
static uint32_t vm_phys_read_memory_4(uint32_t p) { ++old_reads; return p==0x500f4e40?0x550807be:p==0x500f4f44?0x7cc042a6:0; }
static bool NsPpcIsArenaInstruction(uint32_t, bool) { return false; }
static bool NsPpcCanonicalDataAuthority(uint32_t, bool, bool s, bool n) { return s||n; }
#include "native_copy_entry_adapter.inc"
static void reset() {
	captures=mutate_at=mutate_kind=ns_test_private_reads=0; cpu_available=pml_available=true; memset(ram,0,sizeof(ram));
	cpu=GuestDataMmuCpuSnapshot(); cpu.pc=0x500f4e40; cpu.owner_cookie=1; cpu.scope_serial=7;
	pml_live_reset(); pml_live_notify_msr(0); guest_data_mmu_live_reset_geometry(); GuestDataMmuPhysicalGeometry g;
	g.ram_count=1; g.ram[0]=GuestDataMmuPhysicalExtent(0,sizeof(ram),(uintptr_t)ram);
	g.rom=GuestDataMmuPhysicalExtent(0x50000000,sizeof(rom_bytes),(uintptr_t)rom_bytes);
	CHECK(guest_data_mmu_live_register_geometry(g));
}
static NativeCopyEntryObservationRequest request() {
	NativeCopyEntryObservationRequest q={}; q.pc=cpu.pc; q.source=0x1001; q.destination=0x3002; q.length=0x2000;
	q.run_nonce=q.entry_serial=1; return q;
}
static NativeCopyEntryObservationSummary observe(NativeCopyEntryObservationRequest q, std::string *text=0) {
	FILE *f=tmpfile(); CHECK(f); NativeCopyEntryObservationSummary s; guest_data_mmu_live_observe_copy_entry(q,&s,f);
	if(text) { rewind(f); char b[4096]; size_t n; while((n=fread(b,1,sizeof(b),f))) text->append(b,n); }
	fclose(f); return s;
}
static void boundary_tests() {
	for(unsigned boundary=2;boundary<=4;++boundary) for(unsigned kind=1;kind<=8;++kind) {
		reset(); mutate_at=boundary; mutate_kind=kind; std::string text;
		auto s=observe(request(),&text); CHECK(s.status==Status::Changed);
		CHECK(s.passes==(boundary==4?2u:1u)); CHECK(text.find("closure")!=std::string::npos);
		CHECK(text.find("verdict=INCONCLUSIVE")!=std::string::npos);
	}
	reset(); cpu.state.msr=0x10; CHECK(observe(request()).status==Status::Incoherent);
	reset(); auto q=request(); q.lr=1; CHECK(observe(q).status==Status::Changed);
	reset(); pml_available=false; std::string text; CHECK(observe(request(),&text).status==Status::Unavailable);
	CHECK(text.find("cpu_ok=1 pml_ok=0")!=std::string::npos);
}
static void preservation() {
	reset(); std::vector<uint8_t> before(ram,ram+sizeof(ram)), rom_before(rom_bytes,rom_bytes+sizeof(rom_bytes));
	auto snapshot=cpu; auto q=request(); CHECK(observe(q).status==Status::ObservedConsistent);
	CHECK(memcmp(ram,before.data(),sizeof(ram))==0 && memcmp(rom_bytes,rom_before.data(),sizeof(rom_bytes))==0);
	CHECK(cpu.same_exception_delivery_state(snapshot) && arch_state_equal(cpu.state,snapshot.state));
}
static std::vector<std::string> rows(const std::string &text, const char *kind) {
	std::vector<std::string> out; std::istringstream input(text); std::string line;
	while(std::getline(input,line)) if(line.find(kind)!=std::string::npos) out.push_back(line);
	return out;
}
static void parsing_tests() {
	reset(); std::string text; auto q=request(); observe(q,&text); auto list=rows(text," walk ");
	CHECK(list.size()==12); unsigned index=0;
	for(unsigned pass=0;pass<2;++pass) for(unsigned operand=0;operand<2;++operand) {
		uint64_t begin=operand?q.destination:q.source, end=begin+q.length;
		while(begin<end) { uint64_t next=(begin|0xfff)+1; if(next>end) next=end;
			char expected[160]; snprintf(expected,sizeof(expected),"pass=%02x operand=%s range=%016llx,%016llx",pass,operand?"WRITE":"READ",(unsigned long long)begin,(unsigned long long)next);
			CHECK(list[index].find(expected)!=std::string::npos); CHECK(list[index].find("reads=00:")!=std::string::npos); ++index; begin=next;
		}
	}
	// Last secondary slot produces the real 17-word maximum, with exact transcript.
	reset(); cpu.state.msr=0x10; pml_live_notify_msr(0x10); q=request(); q.destination=q.source; q.length=1;
	const unsigned secondary=0xff80, slot=secondary+7*8; ram[slot]=0x80; ram[slot+3]=0x40; ram[slot+7]=2;
	std::vector<uint8_t> before_ram(ram,ram+sizeof(ram)), before_rom(rom_bytes,rom_bytes+sizeof(rom_bytes)); auto before_cpu=cpu;
	text.clear(); auto s=observe(q,&text); CHECK(s.status==Status::ObservedConsistent && s.attempted_reads==68);
	CHECK(memcmp(before_ram.data(),ram,sizeof(ram))==0 && memcmp(before_rom.data(),rom_bytes,sizeof(rom_bytes))==0);
	CHECK(cpu.same_exception_delivery_state(before_cpu) && arch_state_equal(cpu.state,before_cpu.state));
	list=rows(text," walk "); CHECK(list.size()==4); std::string expected="reads=11:";
	for(unsigned h=0;h<2;++h) for(unsigned i=0;i<8;++i) {
		char tuple[48]; snprintf(tuple,sizeof(tuple),"%08x/1/%08x,",(h?secondary:0x40)+i*8,h&&i==7?0x80000040:0); expected+=tuple;
	}
	char tuple[48]; snprintf(tuple,sizeof(tuple),"%08x/1/00000002,",slot+4); expected+=tuple;
	for(const auto &line:list) CHECK(line.substr(line.find("reads="))==expected);
	cpu.state.sdr1=0x100000; pml_live_notify_sdr1(cpu.state.sdr1); text.clear();
	s=observe(q,&text); CHECK(s.status==Status::BackendFailure); list=rows(text," walk "); CHECK(list.size()==4);
	for(const auto &line:list) CHECK(line.substr(line.find("reads="))=="reads=01:00100040/0/--------,");
	// Max-width encoding fixture: literal diagnostic fields, no simulated access.
	Walk max; max.count=17; max.result.status=PAGED_MMU_DATA_BACKEND_FAILURE;
	max.result.ea=max.result.pa=max.result.relevant_sr=max.result.bat_upper=max.result.bat_lower=UINT32_MAX;
	max.result.pte0_address=max.result.pte1_address=max.result.pte0=max.result.pte1=UINT32_MAX;
	max.result.selected_key=max.result.pp=max.result.bat_pair=max.result.pte_slot=255; max.result.pte_secondary=true;
	for(auto &read:max.reads) { read.pa=read.value=UINT32_MAX; read.ok=true; }
	q.run_nonce=q.entry_serial=UINT64_MAX; FILE *f=tmpfile(); CHECK(f); s=NativeCopyEntryObservationSummary(); Writer w(f,s);
	CHECK(emit_walk(w,q,max,255,1,UINT64_MAX,UINT64_MAX)); CHECK(s.emitted_bytes<=1536 && s.completed_records==1); fclose(f);
}
struct FailureStream { std::string phase, delivered; bool short_write, fired; FailureStream(const char *p,bool s):phase(p),short_write(s),fired(false){} };
static int controlled_write(void *opaque,const char *data,int count) {
	auto &f=*static_cast<FailureStream *>(opaque); std::string chunk(data,count);
	if(f.fired) { errno=EIO; return -1; } // fail stdio's retry after a partial write
	if(chunk.find(f.phase)!=std::string::npos) {
		f.fired=true; errno=EIO;
		if(f.short_write) { f.delivered.append(data,count-1); return count-1; }
		return -1;
	}
	f.delivered+=chunk; return count;
}
#if defined(__APPLE__)
static FILE *failure_file(FailureStream &f) { return funopen(&f,0,controlled_write,0,0); }
#else
static ssize_t controlled_write_linux(void *p,const char *b,size_t n) { return controlled_write(p,b,(int)n); }
static FILE *failure_file(FailureStream &f) { cookie_io_functions_t io={}; io.write=controlled_write_linux; return fopencookie(&f,"w",io); }
#endif
static void output_phase_tests() {
	const char *phases[]={" selection "," capture "," walk "," closure "};
	const unsigned complete[]={0,1,2,17};
	for(unsigned i=0;i<4;++i) for(unsigned short_write=0;short_write<2;++short_write) {
		reset(); std::string baseline; observe(request(),&baseline);
		unsigned bytes_before=0, failed_length=0; std::istringstream lines(baseline); std::string line;
		while(std::getline(lines,line)) {
			if(line.find(phases[i])!=std::string::npos) { failed_length=line.size()+1; break; }
			bytes_before+=line.size()+1;
		}
		CHECK(failed_length>0);
		reset(); FailureStream failure(phases[i],short_write); FILE *file=failure_file(failure); CHECK(file);
		if(short_write) CHECK(setvbuf(file,0,_IONBF,0)==0);
		NativeCopyEntryObservationSummary s; guest_data_mmu_live_observe_copy_entry(request(),&s,file);
		if(!failure.fired || s.status!=Status::OutputFailure) fprintf(stderr,"phase=%u short=%u fired=%u status=%u\n",i,short_write,failure.fired,(unsigned)s.status);
		CHECK(failure.fired && s.status==Status::OutputFailure); CHECK(s.completed_records==complete[i]);
		// fwrite acceptance is the ledger unit; buffered failed flush can accept
		// more bytes than the callback delivered, but no record is then complete.
		CHECK(s.emitted_bytes==bytes_before+failed_length-(short_write?1:0));
		CHECK(failure.delivered.size()==bytes_before+(short_write?failed_length-1:0));
		CHECK(s.emitted_bytes<=65536);
		if(i<3) CHECK(rows(failure.delivered," closure ").empty());
		if(short_write) CHECK(failure.delivered.back()!='\n');
		fclose(file);
	}
}
static void comparisons() {
	reset(); Capture a=capture(), b=a;
#define DIFF(field) do { b=a; ++b.field; CHECK(!capture_equal(a,b)); } while(0)
	DIFF(cpu.pc); DIFF(cpu.link_register); DIFF(cpu.gpr1); DIFF(cpu.sprg0); DIFF(cpu.sprg3);
	DIFF(cpu.owner_cookie); DIFF(cpu.scope_serial); DIFF(cpu.state.mapping_generation);
	DIFF(cpu.state.msr); DIFF(cpu.state.sdr1); DIFF(pml.mapping_generation); DIFF(pml.msr); DIFF(pml.sdr1);
	for(unsigned i=0;i<16;++i) { DIFF(cpu.state.sr[i]); DIFF(cpu.state.bat[i]); DIFF(pml.sr[i]); DIFF(pml.bat[i]); }
	DIFF(geometry.generation); DIFF(geometry.geometry.ram_count);
#undef DIFF
	b=a; b.cpu_ok=false; CHECK(!capture_equal(a,b)); b=a; b.pml_ok=false; CHECK(!capture_equal(a,b));
	b=a; b.geometry.configured=false; CHECK(!capture_equal(a,b)); b=a; b.geometry.poisoned=true; CHECK(!capture_equal(a,b));
	for(unsigned i=0;i<3;++i) {
		b=a; auto &e=i<2?b.geometry.geometry.ram[i]:b.geometry.geometry.rom;
		e.present=!e.present; CHECK(!capture_equal(a,b)); e.present=!e.present;
		++e.base; CHECK(!capture_equal(a,b)); --e.base; ++e.size; CHECK(!capture_equal(a,b)); --e.size;
		++e.host_base; CHECK(!capture_equal(a,b));
	}
	auto q=request();
#define CUSTODY(field) do { q=request(); ++q.field; CHECK(capture_status(a,q)==Status::Changed); } while(0)
	CUSTODY(pc); CUSTODY(lr); CUSTODY(r1); CUSTODY(sprg0); CUSTODY(sprg3);
#undef CUSTODY
	Walk x,y;
#define WDIFF(field) do { y=x; ++y.result.field; CHECK(!walk_equal(x,y)); } while(0)
	WDIFF(ea); WDIFF(pa); WDIFF(relevant_sr); WDIFF(selected_key); WDIFF(pp); WDIFF(bat_pair); WDIFF(pte_slot);
	WDIFF(bat_upper); WDIFF(bat_lower); WDIFF(pte0_address); WDIFF(pte1_address); WDIFF(pte0); WDIFF(pte1);
#undef WDIFF
	y=x; y.result.status=PAGED_MMU_DATA_PROTECTION; CHECK(!walk_equal(x,y));
	y=x; y.result.pte_secondary=true; CHECK(!walk_equal(x,y));
	y=x; y.count=1; CHECK(!walk_equal(x,y));
	x.count=1; y=x; y.reads[0].pa=4; CHECK(!walk_equal(x,y)); y=x; y.reads[0].ok=true; CHECK(!walk_equal(x,y));
	y=x; y.reads[0].value=123; CHECK(walk_equal(x,y));
	x.reads[0].ok=true; y=x; y.reads[0].value=123; CHECK(!walk_equal(x,y));
}
static void helpers() {
	reset(); std::string t; auto q=request(); auto s=observe(q,&t);
	CHECK(s.status==Status::ObservedConsistent); CHECK(s.passes==2 && s.walks==12 && captures==4);
	CHECK(s.attempted_reads==0); CHECK(t.find("operand=READ")!=std::string::npos && t.find("operand=WRITE")!=std::string::npos);
	CHECK(t.find("0000000000001001,0000000000002000")!=std::string::npos); CHECK(s.emitted_bytes<63488 && s.completed_records==18);
	q.length=0; CHECK(observe(q).status==Status::InvalidExtent);
	q=request(); q.source=0xfffffff0; q.length=0x20; CHECK(observe(q).status==Status::InvalidExtent);
	q.source=0xfffff000; q.destination=0x1000; q.length=0x1000; CHECK(observe(q).status==Status::ObservedConsistent);
	q.source=q.destination=0; q.length=0x8000; CHECK(observe(q).walks==32);
	q.length=0x8001; CHECK(observe(q).status==Status::PageCap);
	cpu_available=false; t.clear(); s=observe(request(),&t); CHECK(s.status==Status::Unavailable);
	CHECK(t.find("cpu_ok=0 pml_ok=1")!=std::string::npos); cpu_available=true;
	cpu.state.msr=0x10; pml_live_notify_msr(0x10); q=request(); q.length=1;
	t.clear(); s=observe(q,&t); CHECK(s.status==Status::ObservedConsistent && s.attempted_reads==64);
	CHECK(t.find("status=05")!=std::string::npos);
	cpu.state.sr[0]=0x40000000; pml_live_notify_sr(0,0x40000000);
	ram[0x40]=0x80; ram[0x47]=1; q.destination=q.source;
	t.clear(); s=observe(q,&t); CHECK(s.status==Status::ObservedConsistent);
	CHECK(t.find("status=03")!=std::string::npos && t.find("status=06")!=std::string::npos);
	cpu.state.sdr1=0x100000; pml_live_notify_sdr1(cpu.state.sdr1);
	CHECK(observe(q).status==Status::BackendFailure);
	reset(); cpu.state.msr=0x10; pml_live_notify_msr(0x10);
	q=request(); q.source=q.destination=0x40000; q.length=1; mutate_at=3;
	CHECK(observe(q).status==Status::Changed); CHECK(ram[0x1003]==1);
}
static void budgets() {
	reset(); NativeCopyEntryObservationSummary s; Walk walk; Reader r={walk,s}; uint32_t v=123;
	s.attempted_reads=1024; CHECK(!read_word(&r,0,&v)); CHECK(s.status==Status::ReadCap);
	CHECK(s.attempted_reads==1024 && v==123 && walk.count==0);
	FILE *f=tmpfile(); CHECK(f); s=NativeCopyEntryObservationSummary(); Writer w(f,s); Record line; line.add("record\n");
	s.emitted_bytes=62464; CHECK(!w.emit(line,2048)); CHECK(s.status==Status::OutputCap); CHECK(w.emit(line,2048,true)); fclose(f);
	s=NativeCopyEntryObservationSummary(); Writer absent(0,s); CHECK(!absent.emit(line,2048)); CHECK(s.status==Status::OutputFailure);
	f=fopen(__FILE__,"r"); CHECK(f); s=NativeCopyEntryObservationSummary(); Writer bad(f,s);
	CHECK(!bad.emit(line,2048)); CHECK(s.status==Status::OutputFailure && s.completed_records==0); fclose(f);
	f=tmpfile(); CHECK(f); CHECK(close(fileno(f))==0); s=NativeCopyEntryObservationSummary(); Writer flush_bad(f,s);
	CHECK(!flush_bad.emit(line,2048)); CHECK(s.status==Status::OutputFailure && s.completed_records==0); fclose(f);
	// Real worst-case 32 walks, each misses after 16 words; full raw evidence.
	reset(); cpu.state.msr=0x10; pml_live_notify_msr(0x10); auto q=request();
	q.source=0x1000; q.destination=0x11000; q.length=0x8000;
	std::string receipt; s=observe(q,&receipt); CHECK(s.status==Status::ObservedConsistent);
	CHECK(s.walks==32 && s.attempted_reads==512 && s.emitted_bytes==receipt.size());
	CHECK(receipt.size()+1024<=65536); CHECK(s.completed_records==38);
}
static void adapter_reset(bool on) {
	reset(); ns_nk_copy_entry_enabled=1; ns_nk_copy_entry_typed_enabled=on;
	ns_nk_copy_entry_typed_selected=ns_nk_copy_entry_typed_invalid=false;
	ns_nk_copy_entry_typed_output_failed=false; ns_nk_copy_entry_typed_aux_bytes=0;
	ns_nk_copy_entry_seen[0]=ns_nk_copy_entry_seen[1]=100; ns_nk_copy_entry_overlaps=100; old_reads=0;
}
static powerpc_registers regs() { powerpc_registers r={}; r.pc=cpu.pc; r.gpr[3]=0x1000; r.gpr[4]=0xf1ad34; r.gpr[5]=4; return r; }
static void adapters() {
	adapter_reset(false); auto r=regs(), saved=r; ns_nk_copy_entry_audit(&r,r.pc);
	CHECK(captures==0 && !ns_nk_copy_entry_typed_selected); CHECK(old_reads==1 && ns_nk_copy_entry_seen[0]==101 && ns_nk_copy_entry_overlaps==101);
	CHECK(memcmp(&saved,&r,sizeof(r))==0);
	adapter_reset(true); r=regs(); saved=r; ns_nk_copy_entry_audit(&r,r.pc);
	CHECK(captures==4 && ns_nk_copy_entry_typed_selected); CHECK(memcmp(&saved,&r,sizeof(r))==0);
	CHECK(old_reads==1 && ns_nk_copy_entry_seen[0]==101 && ns_nk_copy_entry_overlaps==101);
	ns_nk_copy_entry_audit(&r,r.pc); CHECK(captures==4);
	adapter_reset(true); r=regs(); r.pc=0x500f4f44; ns_nk_copy_entry_audit(&r,r.pc);
	CHECK(captures==0 && !ns_nk_copy_entry_typed_selected);
	r.pc=cpu.pc; r.gpr[5]=0x9000; ns_nk_copy_entry_audit(&r,r.pc); CHECK(captures==1 && ns_nk_copy_entry_typed_selected);
	r.gpr[5]=4; ns_nk_copy_entry_audit(&r,r.pc); CHECK(captures==1);
	adapter_reset(true); r=regs(); r.gpr[5]=0; ns_nk_copy_entry_audit(&r,r.pc);
	CHECK(ns_nk_copy_entry_typed_invalid && !ns_nk_copy_entry_typed_selected && captures==0);
	r.gpr[5]=4; ns_nk_copy_entry_audit(&r,r.pc); CHECK(captures==4);
	// Actual auxiliary failure must forbid any later apparently green selection.
	FILE *saved_stderr=stderr; FILE *broken=tmpfile(); CHECK(broken); CHECK(close(fileno(broken))==0);
	stderr=broken; adapter_reset(true); r=regs(); r.gpr[5]=0;
	ns_nk_copy_entry_audit(&r,r.pc); r.gpr[5]=4; ns_nk_copy_entry_audit(&r,r.pc);
	stderr=saved_stderr; CHECK(ns_nk_copy_entry_typed_output_failed && captures==0); fclose(broken);
	broken=tmpfile(); CHECK(broken); CHECK(close(fileno(broken))==0); stderr=broken;
	adapter_reset(false); ns_nk_copy_entry_enabled=-1;
	setenv("NS_M18_NK_COPY_ENTRY_AUDIT","1",1); setenv("NS_JIT_NO_CHAIN","1",1); setenv("NS_M18_NK_COPY_ENTRY_TYPED","1",1);
	ns_nk_copy_entry_audit_init(); r=regs(); ns_nk_copy_entry_audit(&r,r.pc);
	stderr=saved_stderr; CHECK(ns_nk_copy_entry_typed_output_failed && captures==0); fclose(broken);
	adapter_reset(false); ns_nk_copy_entry_enabled=-1; unsetenv("NS_M18_NK_COPY_ENTRY_AUDIT");
	ns_nk_copy_entry_audit_init(); CHECK(!ns_nk_copy_entry_typed_enabled);
	adapter_reset(false); ns_nk_copy_entry_enabled=-1; setenv("NS_M18_NK_COPY_ENTRY_AUDIT","1",1); unsetenv("NS_JIT_NO_CHAIN");
	ns_nk_copy_entry_audit_init(); CHECK(!ns_nk_copy_entry_typed_enabled);
	// Whole-prefix budget, including actual init/refusal outside helper ledger.
	FILE *all=tmpfile(); CHECK(all); stderr=all; adapter_reset(false); ns_nk_copy_entry_enabled=-1;
	setenv("NS_JIT_NO_CHAIN","1",1); ns_nk_copy_entry_audit_init();
	cpu.state.msr=0x10; pml_live_notify_msr(0x10); r=regs(); r.msr=cpu.state.msr;
	r.gpr[5]=0; ns_nk_copy_entry_audit(&r,r.pc);
	r.gpr[3]=0x1000; r.gpr[4]=0xf18000; r.gpr[5]=0x8000; ns_nk_copy_entry_audit(&r,r.pc);
	fflush(all); stderr=saved_stderr; rewind(all); unsigned typed_bytes=0, typed_rows=0;
	char line[4096]; while(fgets(line,sizeof(line),all)) if(strncmp(line,"[NK-COPY-TYPED]",15)==0) {
		typed_bytes+=strlen(line); ++typed_rows;
	}
	CHECK(typed_rows==40 && typed_bytes<=65536 && ns_nk_copy_entry_typed_aux_bytes>0);
	fclose(all);
}
static void unsuppressed_tests() {
	std::vector<std::string> reference;
	for(unsigned mode=0;mode<3;++mode) {
		adapter_reset(false); ns_nk_copy_entry_enabled=-1;
		ns_nk_copy_entry_seen[0]=ns_nk_copy_entry_seen[1]=ns_nk_copy_entry_overlaps=ns_nk_copy_entry_rejected=0;
		setenv("NS_M18_NK_COPY_ENTRY_AUDIT","1",1); setenv("NS_JIT_NO_CHAIN","1",1);
		if(mode==0) unsetenv("NS_M18_NK_COPY_ENTRY_TYPED"); else setenv("NS_M18_NK_COPY_ENTRY_TYPED",mode==1?"0":"1",1);
		FILE *file=tmpfile(); CHECK(file); FILE *previous_stderr=stderr; stderr=file;
		ns_nk_copy_entry_audit_init(); cpu.state.msr=0x10; pml_live_notify_msr(0x10);
		auto r=regs(); r.msr=cpu.state.msr; auto before=r; auto cpu_before=cpu;
		std::vector<uint8_t> memory(ram,ram+sizeof(ram)), rom(rom_bytes,rom_bytes+sizeof(rom_bytes));
		ns_nk_copy_entry_audit(&r,r.pc); fflush(file); stderr=previous_stderr;
		CHECK(memcmp(&r,&before,sizeof(r))==0); CHECK(cpu.same_exception_delivery_state(cpu_before) && arch_state_equal(cpu.state,cpu_before.state));
		CHECK(memcmp(memory.data(),ram,sizeof(ram))==0 && memcmp(rom.data(),rom_bytes,sizeof(rom_bytes))==0);
		CHECK(ns_nk_copy_entry_seen[0]==1 && ns_nk_copy_entry_seen[1]==0 && ns_nk_copy_entry_overlaps==1 && ns_nk_copy_entry_rejected==0);
		CHECK(old_reads==2); CHECK(captures==(mode==2?4u:0u)); CHECK(ns_test_private_reads==(mode==2?64u:0u));
		rewind(file); std::string text; char buffer[4096]; size_t n; while((n=fread(buffer,1,sizeof(buffer),file))) text.append(buffer,n); fclose(file);
		auto old=rows(text,"[NK-COPY-ENTRY]"); CHECK(old.size()==2 && rows(text,"[NK-COPY-ENTRY] pre").size()==1);
		if(mode==0) reference=old; else CHECK(old==reference);
		if(mode==2) CHECK(text.rfind("[NK-COPY-TYPED]")<text.find("[NK-COPY-ENTRY] pre"));
		else CHECK(text.find("[NK-COPY-TYPED]")==std::string::npos);
	}
}
static void call_snapshot_tests() {
    reset();
    for(unsigned i=0;i<848;++i) { ram[0x1f80+i]=uint8_t(i*37); ram[0x3f80+i]=uint8_t(i*19); }
    const auto before_cpu=cpu;
    const std::vector<uint8_t> before_ram(ram,ram+sizeof(ram));
    CopyCallSnapshot out;
    CHECK(guest_data_mmu_live_copy_call_snapshot(0x1f80,0x3f80,848,&out)==Status::ObservedConsistent);
    CHECK(out.walk_count==4 && out.size==848 && out.owner==1 && out.scope==7);
    CHECK(memcmp(out.source,ram+0x1f80,848)==0 && memcmp(out.destination,ram+0x3f80,848)==0);
    CHECK(memcmp(ram,before_ram.data(),sizeof(ram))==0 && arch_state_equal(cpu.state,before_cpu.state));
    for(unsigned boundary=2;boundary<=5;++boundary) for(unsigned kind=1;kind<=8;++kind) {
        reset(); mutate_at=boundary; mutate_kind=kind;
        CHECK(guest_data_mmu_live_copy_call_snapshot(0x1f80,0x3f80,848,&out)==Status::Changed);
        CHECK(out.size==0);
    }
    // Distinct nonidentity pages: 16 bytes then832 bytes, EA backing poisoned.
    reset(); cpu.state.msr=0x10; pml_live_notify_msr(0x10);
    const auto pte=[](unsigned ea,unsigned pa) {
        const unsigned slot=(ea>>12)*64; ram[slot]=0x80;
        ram[slot+4]=uint8_t(pa>>24);ram[slot+5]=uint8_t(pa>>16);
        ram[slot+6]=uint8_t(pa>>8);ram[slot+7]=uint8_t(pa)|2;
    };
    pte(0x1000,0x6000);pte(0x2000,0x9000);pte(0x3000,0xa000);pte(0x4000,0xc000);
    for(unsigned i=0;i<848;++i) {
        ram[i<16?0x6ff0+i:0x9000+i-16]=uint8_t(i*37);
        ram[i<16?0xaff0+i:0xc000+i-16]=uint8_t(i*19);
    }
    // Equal payload at the alternate PA isolates walk authority from byte equality.
    memcpy(ram+0x8000,ram+0x9000,832);
    const std::vector<uint8_t> mapped_before(ram,ram+sizeof(ram));
    CHECK(guest_data_mmu_live_copy_call_snapshot(0x1ff0,0x3ff0,848,&out)==Status::ObservedConsistent);
    CHECK(out.walk_count==4 && out.walks[0].pa==0x6ff0 && out.walks[1].pa==0x9000 &&
        out.walks[2].pa==0xaff0 && out.walks[3].pa==0xc000);
    for(unsigned i=0;i<848;++i) CHECK(out.source[i]==uint8_t(i*37) && out.destination[i]==uint8_t(i*19));
    CHECK(memcmp(ram,mapped_before.data(),sizeof(ram))==0);
    // A no-generation remap after the first payload pass must refuse.
    captures=0;mutate_at=3;mutate_kind=9;
    CHECK(guest_data_mmu_live_copy_call_snapshot(0x1ff0,0x3ff0,848,&out)==Status::Changed);
    CHECK(out.size==0);
    mutate_at=0;ram[0x80]=0; // Missing second source page cannot return first-page data.
    CHECK(guest_data_mmu_live_copy_call_snapshot(0x1ff0,0x3ff0,848,&out)==Status::BackendFailure);
    CHECK(out.size==0);
    reset(); cpu.state.msr=0x10;
    CHECK(guest_data_mmu_live_copy_call_snapshot(0x1000,0x3000,64,&out)==Status::Incoherent);
    reset(); CHECK(guest_data_mmu_live_copy_call_snapshot(0x1000,0x3000,849,&out)==Status::InvalidExtent);
    CHECK(guest_data_mmu_live_copy_call_snapshot(0xfffffffc,0x3000,64,&out)==Status::InvalidExtent);
    reset(); CHECK(guest_data_mmu_live_copy_call_snapshot(0x1ffff,0x3000,64,&out)==Status::BackendFailure);
    reset(); cpu.state.msr=0x10; pml_live_notify_msr(0x10);
    ram[0x40]=0x80; ram[0x46]=0x40; ram[0x47]=2;
    for(unsigned i=0;i<64;++i) ram[0x4000+i]=uint8_t(i+1);
    CHECK(guest_data_mmu_live_copy_call_snapshot(0x1000,0x1100,64,&out)==Status::ObservedConsistent);
    CHECK(out.walks[0].pa==0x4000 && out.walks[1].pa==0x4100 && out.source[0]==1);
    CHECK(ram[0x47]==2);
}
int main() { call_snapshot_tests(); comparisons(); helpers(); boundary_tests(); preservation(); parsing_tests(); output_phase_tests(); budgets(); adapters(); unsuppressed_tests(); printf("NATIVE-COPY-TYPED PASS checks=%u real_adapter=1\n",checks); }
