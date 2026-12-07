#!/usr/bin/env python3
"""Qualify exact CPU scope/predicate source; not an execute/JIT integration run."""
import pathlib, subprocess, tempfile
root = pathlib.Path(__file__).resolve().parents[1]
source = (root/'src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp').read_text()
start = source.index('struct GuestDataMmuCpuExecutionTls {')
end = source.index('} // anonymous namespace', start)
scope = source[start:end]
start = source.index('bool guest_data_mmu_live_matches_registers(')
end = source.index('\nbool guest_data_mmu_live_capture_cpu_snapshot(', start)
predicate = source[start:end]
code = '#include <cstdint>\n#include <cassert>\n#include <thread>\n#include <cstring>\n#include <string>\n#include "wp4_program_witness.h"\nstruct powerpc_registers {};\n' + r'''
namespace wp4_program_witness {
std::atomic<bool> active{false},enabled{false};
Core &core(){static Core recorder;return recorder;}
std::string transcript;
bool sink(void *,const char *p,size_t n){transcript.append(p,n);return true;}
}
extern "C" void ns_dispatch_observe_arm(uint64_t bit){assert(bit==NS_DOBS_WP4_PROGRAM && wp4_program_witness::active.load());}
''' + scope + predicate + r'''
int main() {
 powerpc_registers a,b; int owner1,owner2;
 auto match=guest_data_mmu_live_matches_registers;
 assert(!match(&a,(uintptr_t)&owner1,1));
 uint64_t first;
 {
  GuestDataMmuCpuExecutionScope outer(&owner1,&a);
  first=s_guest_data_mmu_cpu_tls.scope_serial;
  assert(match(&a,(uintptr_t)&owner1,first));
  assert(!match(nullptr,(uintptr_t)&owner1,first));
  assert(!match(&b,(uintptr_t)&owner1,first));
  assert(!match(&a,(uintptr_t)&owner2,first));
  assert(!match(&a,(uintptr_t)&owner1,first+1));
  assert(!match(&a,0,first)); assert(!match(&a,(uintptr_t)&owner1,0));
  std::thread t([&]{assert(!match(&a,(uintptr_t)&owner1,first));});t.join();
  { GuestDataMmuCpuExecutionScope nested(&owner2,&b);
    assert(!match(&a,(uintptr_t)&owner1,first));
    assert(match(&b,(uintptr_t)&owner2,s_guest_data_mmu_cpu_tls.scope_serial)); }
  assert(!match(&a,(uintptr_t)&owner1,first));
  assert(match(&a,(uintptr_t)&owner1,s_guest_data_mmu_cpu_tls.scope_serial));
 }
 assert(!match(&a,(uintptr_t)&owner1,s_guest_data_mmu_cpu_tls.scope_serial));
 s_guest_data_mmu_cpu_tls.scope_serial=UINT64_MAX;
 {GuestDataMmuCpuExecutionScope wrap(&owner1,&a);assert(s_guest_data_mmu_cpu_tls.scope_serial==1);}

 // The new observer must invalidate on the REAL scope advance before it can
 // restore an identical owner later. This is not simulated by calling stop().
 using namespace wp4_program_witness;
 core().configure("0123456789abcdef",true,false,true,sink,nullptr);
 Snapshot observed;observed.pc=0x400c;observed.r5=0x01234567;observed.r6=0x89abcdef;observed.r7=0x6a17;
 Identity id={uintptr_t(&owner1),uintptr_t(&a),s_guest_data_mmu_cpu_tls.scope_serial,1};
 core().begin(observed,id,0,0,true);assert(active.load());
 {GuestDataMmuCpuExecutionScope change(&owner1,&a);assert(!active.load());}
 assert(!strcmp(core().status,"unmeasured"));assert(transcript.find("execution-scope-change")!=std::string::npos);
}
'''
with tempfile.TemporaryDirectory(prefix='ns-owner-') as directory:
    path = pathlib.Path(directory)
    (path/'owner.cpp').write_text(code)
    subprocess.run(['clang++','-std=c++17','-pthread','-I'+str(root/'src/include'),str(path/'owner.cpp'),'-o',str(path/'owner')],check=True, timeout=120)
    subprocess.run([str(path/'owner')],check=True, timeout=30)
print('PASS actual extracted TLS/scope/predicate: missing/wrong/register/owner/scope/nesting/thread/wrap; no execute/JIT end-to-end claim')
