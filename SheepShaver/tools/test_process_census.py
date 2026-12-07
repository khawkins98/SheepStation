#!/usr/bin/env python3
"""Offline census/transport/68k ABI coverage; fake traps do not qualify a live arm."""
import json
import re
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]


class ProcessCensusTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="process-census-test-")
        cls.binary = Path(cls.temp.name) / "census"
        subprocess.run([
            "c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
            "-I", str(ROOT / "src/uitest"), "-I", str(ROOT / "src/include"),
            str(ROOT / "src/process_census_test.cpp"), "-o", str(cls.binary),
        ], check=True, timeout=120)
        result = subprocess.run([str(cls.binary)], check=True, text=True, capture_output=True, timeout=30)
        cls.output, cls.trace = result.stdout, result.stderr

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def test_production_walk_and_adapter_contracts(self):
        self.assertIn("process_census: ALL OK", self.output)
        data = json.loads(self.output.splitlines()[0])
        self.assertEqual(data["nonce"], "test-nonce")
        self.assertTrue(data["complete"])
        self.assertEqual(data["enumeration"]["terminalErr"], -600)
        self.assertEqual(data["enumeration"]["terminalPSN"], [0, 0])
        self.assertEqual(data["processes"][1]["name"], "Adobe Photoshop 7.0")
        self.assertEqual(data["processes"][1]["appSpec"]["vRefNum"], -1)

    def test_bare_gate_refuses_before_any_guest_work(self):
        # C++ also asserts unchanged Execute68k, guest trap/alloc/dispose and
        # host scratch/proc allocation counters at this production entry point.
        result = json.loads(next(line[len("BARE-RESULT "):] for line in self.output.splitlines() if line.startswith("BARE-RESULT ")))
        self.assertEqual(result["status"], "UNAVAILABLE")
        self.assertFalse(result["complete"])
        self.assertEqual(result["reason"], "guest-mode-required")
        self.assertIsNone(result["current"]["err"])
        self.assertEqual(result["processes"], [])
        self.assertNotIn("BEGIN nonce=bare-gate ", self.trace)

    def test_actual_thunk_encodings_against_apple_inline_contract(self):
        # Independent byte pins, plus the fixture executes each instruction and
        # validates Pascal stack cleanup against the trap double. No PPC/ROM boot.
        expected = {
            "00000037": "3f3c80002f083f3c0037a88f301f4e75",
            "00000038": "3f3c80002f083f3c0038a88f301f4e75",
            "00000039": "3f3c80002f0870ff2f003f3c0039a88f301f4e75",
            "0000003a": "3f3c80002f082f093f3c003aa88f301f4e75",
        }
        actual = dict(line.split()[1:] for line in self.output.splitlines() if line.startswith("THUNK "))
        self.assertEqual(actual, expected)

    def test_real_uidump_transport_remains_request_scoped(self):
        binary = Path(self.temp.name) / "transport"
        subprocess.run([
            "c++", "-std=c++17", "-Wall", "-I", str(ROOT / "src/uitest"),
            str(ROOT / "src/ui_introspect_serialize_test.cpp"), "-o", str(binary),
        ], check=True, timeout=120)
        # ui_introspect_serialize_test.cpp has two 2.6 s sleep windows (~5.4 s total),
        # so 120 s preserves >=10x headroom under host load.
        output = subprocess.run([str(binary)], check=True, text=True, capture_output=True, timeout=120).stdout
        self.assertIn("ui_introspect_serialize: ALL OK", output)

    def test_fault_recorder_real_functions_with_bounded_memory_double(self):
        # Compile the production recorder, substituting only CPU/memory inputs.
        # This proves refusal/bounds and pair ownership, not a returning guest.
        glue = (ROOT / "src/kpx_cpu/sheepshaver_glue.cpp").read_text()
        recorder = glue.split("bool ns_process_census_fault_diag_active = false;", 1)[1]
        recorder = recorder.split('extern "C" void ns_chrp_transition_later_from_glue', 1)[0]
        source = r'''
#include <cassert>
#include <cstring>
#include <cstdio>
#include <cstdint>
#include <initializer_list>
#include <cstdlib>
#define EMULATED_PPC 1
#include "process_census_entry_diag.h"
using uint8=uint8_t; using uint32=uint32_t; using uint64=uint64_t;
struct Regs { uint32 gpr[32]={}; };
struct CPU {
    Regs regs; uint32 pc=0;
    uint32 ns_guest_pc_ppc(){return pc;}
    uint32 ns_guest_lr_ppc(){return 0;}
    uint32 msr_reg(){return 0xd032;}
    uint32 srr0_reg(){return 0x6806e604;}
    uint32 srr1_reg(){return 0x2d032;}
    uint32 dar_reg(){return 0xbadc0de;}
    uint32 dsisr_reg(){return 0x40000000;}
    uint32 sdr1_reg(){return 0;}
    uint32 gpr(unsigned i){return regs.gpr[i];}
    const Regs *ns_test_native_ab_registers(){return &regs;}
} cpu, *ppc_cpu=&cpu;
static NSProcessCensusEntryDiagState ns_pcdiag;
static unsigned ns_pcdiag_kind=0, ns_pcdiag_sequence=1, ns_pcdiag_selector=0x37;
static unsigned ns_pcdiag_result_stack_bytes=2;
static void ns_pcdiag_registers(const char *){}
static uint32 ns_nk_live_kdp_base(uint32){return 0x4000;}
static const uint32 XLM_68K_R25=0x2810;
static uint8 mem[0x10000]={};
static bool mismatch=false;
static unsigned reads=0, views=0;
static unsigned view_fail=0;
static uint32 view_ea[8]={}, view_size[8]={};
static bool ns_pcdiag_read(uint64 base,uint32 ea,unsigned n,uint8 *out){
    ++reads;
    if(!n || n>32 || uint64(ea)+n>sizeof mem)return false;
    memcpy(out,mem+ea,n);
    if(mismatch && base==0x440000000000ull)out[0]^=1;
    return true;
}
static bool ns_pcdiag_views(const char *,uint32 ea,unsigned n){
    assert(n && n<=32);
    if(views<8){view_ea[views]=ea;view_size[views]=n;}
    ++views;return views!=view_fail;
}
bool ns_process_census_fault_diag_active = false;
''' + recorder + r'''
static void reset(unsigned kind=1){
    ns_pcdiag={};ns_pcdiag.entered=true;ns_pcdiag.depth=2;
    ns_pcft={};ns_pcdiag_rts={};ns_pcdiag_kind=kind;ns_pcdiag_selector=0x37;ns_pcdiag_sequence=1;ns_pcnt={};
    ns_pcdiag_result_stack_bytes=2;
    ns_pcdiag_fault_prepare(0x1000);cpu={};mismatch=false;reads=views=view_fail=0;
    ns_process_census_fault_diag_active=true;
    ns_process_census_native_diag_active=false;
}
int main(){
    reset();assert(ns_pcdiag_code_views(0x2000,48));
    assert(views==2 && view_ea[0]==0x2000 && view_size[0]==32 &&
           view_ea[1]==0x2020 && view_size[1]==16);
    for(unsigned fail : {1u,2u}){
        reset();view_fail=fail;assert(!ns_pcdiag_code_views(0x2000,48));
        assert(views==2); // a matching head never hides a failed return tail
    }
    for(unsigned n : {0u,32u,33u,37u,39u,43u,45u,47u,49u,64u,75u,77u}){
        reset();assert(!ns_pcdiag_code_views(0x2000,n) && views==0);
    }
    reset();assert(!ns_pcdiag_code_views(0xfffffff0,48) && views==0);
    reset();assert(ns_pcdiag_code_views(0x2000,2) && views==1 && view_size[0]==2);
    for(unsigned size : {38u,44u,42u,76u}){
        reset();assert(ns_pcdiag_code_views(0x2000,size));
        const unsigned pieces=(size+31)/32;
        assert(views==pieces);
        for(unsigned i=0;i<pieces;++i){
            assert(view_ea[i]==0x2000+32*i);
            assert(view_size[i]==(size-32*i>32 ? 32 : size-32*i));
        }
        for(unsigned fail=1;fail<=pieces;++fail){
            reset();view_fail=fail;assert(!ns_pcdiag_code_views(0x2000,size));
            assert(views==pieces); // a good final piece cannot mask an earlier mismatch
        }
    }
    // Exercise the real begin/end firewall, not an equivalent test predicate.
    unsetenv("NS_UI_PROCESS_CENSUS_FAULT_DIAG");
    unsetenv("NS_UI_PROCESS_CENSUS_NATIVE_DIAG");
    const unsigned sizes[]={38,44,42,76};
    for(unsigned i=0;i<4;++i){
        reset();ns_pcdiag={};
        assert(ns_process_census_diag_begin(1,0x2000,sizes[i],0x8000,240,0x37+i));
        assert(ns_pcdiag_selector==0x37+i && ns_pcdiag.code==0x2000 && ns_pcdiag.active);
        assert(ns_pcdiag_result_stack_bytes==6);
        assert(!ns_process_census_diag_begin(1,0x3000,sizes[i],0x8000,240,0x37+i)); // active owner
        assert(ns_pcdiag.enter(0x2000,1));ns_pcdiag.returned=true;
        ns_pcdiag.observe_return(0x284c,3);
        assert(!ns_process_census_diag_end()); // descendant FE41 cannot authenticate
        reset();ns_pcdiag={};
        assert(ns_process_census_diag_begin(1,0x2000,sizes[i],0x8000,240,0x37+i));
        assert(ns_pcdiag.enter(0x2000,1));ns_pcdiag.observe_return(0x284c,2);ns_pcdiag.returned=true;
        assert(ns_process_census_diag_end() && !ns_pcdiag.active);
        for(unsigned bad : {0u,8u,24u,239u,241u}){
            reset();ns_pcdiag={};
            assert(!ns_process_census_diag_begin(1,0x2000,sizes[i],0x8000,bad,0x37+i) && views==0);
        }
        for(unsigned j=0;j<4;++j)if(i!=j){
            reset();ns_pcdiag={};
            assert(!ns_process_census_diag_begin(1,0x2000,sizes[j],0x8000,240,0x37+i) && views==0);
        }
    }
    reset();ns_pcdiag={};assert(!ns_process_census_diag_begin(1,0xfffffff0,76,0x8000,240,0x3a) && views==0);
    reset();ns_pcdiag={};assert(!ns_process_census_diag_begin(1,0x2000,76,0xfffffff0,240,0x3a) && views==0);
    reset();ns_pcdiag={};assert(!ns_process_census_diag_begin(1,0x2000,76,0x8001,240,0x3a) && views==0);
    reset();ns_pcdiag={};assert(!ns_process_census_diag_begin(1,0x2000,76,0x8000,240,0x3b) && views==0);
    reset();ns_pcdiag={};view_fail=3;
    assert(!ns_process_census_diag_begin(1,0x2000,76,0x8000,240,0x3a) && !ns_pcdiag.active);
    // W26/full thunks save A2 before pushing the OSErr. SP-2 belongs to
    // that saved register, and cannot certify the actual SP-6 result store.
    reset();ns_pcdiag_result_stack_bytes=6;cpu.regs.gpr[1]=0x1000;cpu.regs.gpr[4]=0xffff8000;cpu.pc=0x1234;
    ns_process_census_diag_instruction(cpu.pc,0xb481fffe,2,false);
    assert(!ns_pcft.store_pending);
    ns_process_census_diag_instruction(cpu.pc,0xb481fffa,2,false);
    assert(ns_pcft.store_pending);
    mem[0xffa]=0x80;mem[0xffb]=0;cpu.regs.gpr[1]=0xffa;cpu.pc+=4;
    ns_process_census_diag_instruction(0x1234,0xb481fffa,2,true);
    assert(ns_pcft.store_control);
    reset(0);cpu.regs.gpr[1]=0x1000;cpu.pc=0x680a73a8;
    ns_process_census_diag_instruction(cpu.pc,0x83010000,2,false);
    cpu.pc=0x680a73ac;cpu.regs.gpr[24]=0x284c;
    ns_process_census_diag_instruction(0x680a73a8,0x83010000,2,true);
    assert(ns_pcdiag_rts.complete());
    ns_process_census_diag_route(0x4000,1);assert(!ns_pcdiag_rts.escaped);
    ns_process_census_diag_route(0x4000,2);assert(!ns_pcdiag_rts.complete());

    reset();cpu.regs.gpr[1]=0x1000;cpu.regs.gpr[4]=0xffff8000;cpu.pc=0x1234;
    ns_process_census_diag_instruction(cpu.pc,0xb481fffe,2,false);
    mem[0xffe]=0x80;mem[0xfff]=0;cpu.regs.gpr[1]=0xffe;cpu.pc+=4;
    ns_process_census_diag_instruction(0x1234,0xb481fffe,2,true);
    assert(ns_pcft.store_control && !ns_pcft.store_pending);
    cpu.regs.gpr[27]=0xaf0;cpu.regs.gpr[4]=2;mem[0xaf0]=mem[0xaf1]=0;
    cpu.pc=0x680662c8;
    ns_process_census_diag_instruction(cpu.pc,0xb09b0000,2,false);
    mem[0xaf1]=2;cpu.pc+=4;
    ns_process_census_diag_instruction(0x680662c8,0xb09b0000,2,true);
    assert(ns_pcft.stores==1 && ns_pcft.af0_before_ok && !ns_pcft.store_pending);
    assert(ns_pcft.af0_before[1]==0 && ns_pcft.af0_error_seen);
    assert(ns_process_census_fault_diag_active); // AF0 alone keeps return-source coverage
    cpu.pc=0x680a73a8;
    ns_process_census_diag_instruction(cpu.pc,0x83010000,2,false);
    cpu.pc+=4;cpu.regs.gpr[24]=0x7fffdead;
    ns_process_census_diag_instruction(0x680a73a8,0x83010000,2,true);
    assert(!ns_process_census_fault_diag_active);

    reset();cpu.regs.gpr[1]=0x1000;cpu.pc=0x680a73a8;
    ns_process_census_diag_instruction(cpu.pc,0x83010000,2,false);
    cpu.pc+=4;cpu.regs.gpr[24]=0x7fffdead;
    ns_process_census_diag_instruction(0x680a73a8,0x83010000,2,true);
    assert(ns_pcft.bad_return && ns_process_census_fault_diag_active);
    // Poison can be upstream of the address error; its first observation must
    // not turn the instruction hook off before the AF0 writer runs.
    cpu.regs.gpr[27]=0xaf0;cpu.regs.gpr[4]=2;mem[0xaf0]=mem[0xaf1]=0;
    cpu.pc=0x680662c8;
    ns_process_census_diag_instruction(cpu.pc,0xb09b0000,2,false);
    mem[0xaf1]=2;cpu.pc+=4;
    ns_process_census_diag_instruction(0x680662c8,0xb09b0000,2,true);
    assert(ns_pcft.af0_error_seen && !ns_process_census_fault_diag_active);

    reset();cpu.regs.gpr[27]=0xaf0;cpu.pc=0x680662c8;
    ns_process_census_diag_instruction(cpu.pc,0xb09b0000,2,false);
    cpu.pc=0x600;ns_process_census_diag_instruction(cpu.pc,0x60000000,2,false);
    assert(!ns_pcft.store_pending); // lost post cannot complete on a later retry

    reset();
    const uint8 h[]={0xaa,0xfe,7,0,0,0,0,0,0,0x8e,0,0};
    const uint8 rr[]={0,0,0,0xe0,0,1,0,12,0,0,0x30,0,0,0,0,0,0,0,0,0x37};
    const uint8 tv[]={0,0,0x40,0,0,0,0x50,0};
    memcpy(mem+0x2000,h,12);memcpy(mem+0x200c,rr,20);memcpy(mem+0x3000,tv,8);
    ns_pcdiag_descriptor(0x2000);assert(ns_pcft.native_code==0x4000 && reads==6);
    cpu.pc=0x4000;cpu.regs.gpr[2]=0x5000;
    ns_process_census_diag_instruction(cpu.pc,0x3882281c,2,false);
    assert(ns_pcft.native_seen);
    for(unsigned selector=0x37;selector<=0x3a;++selector){
        reset();ns_pcdiag_selector=selector;mem[0x201f]=selector;
        ns_pcdiag_descriptor(0x2000);assert(ns_pcft.native_code==0x4000 && ns_pcft.native_toc==0x5000);
        mem[0x201f]=selector==0x37 ? 0x38 : 0x37;
        ns_pcdiag_descriptor(0x2000);assert(!ns_pcft.native_code && !ns_pcft.native_toc);
    }
    memcpy(mem+0x200c,rr,20);
    reset();mem[0x200b]=1;memcpy(mem+0x2020,rr,20);
    ns_pcdiag_descriptor(0x2000);assert(!ns_pcft.native_code); // duplicate selector
    reset();mem[0x200a]=0xff;mem[0x200b]=0xff;
    ns_pcdiag_descriptor(0x2000);assert(!ns_pcft.native_code && reads==2); // cap before walk
    reset();memcpy(mem+0x2000,h,12);mismatch=true;
    ns_pcdiag_descriptor(0x2000);assert(!ns_pcft.native_code && reads==2);
    reset();ns_pcdiag_descriptor(0xfffffff8);assert(!ns_pcft.native_code && reads==1);

    reset();ns_pcft.instructions=2000000;
    ns_process_census_diag_instruction(0x1234,0x60000000,2,false);
    assert(!ns_process_census_fault_diag_active);
    for(unsigned i=0;i<10;++i)ns_pcdiag_trace_dump("cap-test");
    assert(ns_pcft.dumps==11); // sink emits at most four WINDOW records

    reset();ns_process_census_native_diag_active=true;
    cpu.pc=0x6806e604;
    ns_process_census_diag_instruction(cpu.pc,0x0fff0001,2,false);
    cpu.pc=0x00f14700;
    ns_process_census_diag_instruction(0x6806e604,0x0fff0001,2,true);
    assert(ns_pcnt.last_paired);
    ns_process_census_diag_block(cpu.pc,cpu.pc+4,1,2,false);
    ns_process_census_diag_block(0x1234,0x1238,1,3,false);
    ns_process_census_diag_block(0x1234,0x1238,1,3,true);
    assert(ns_pcnt.blocks==1 && ns_pcnt.pending && ns_pcnt.foreign==1);
    cpu.pc=0x00f13d40;
    ns_process_census_diag_block(0x00f14700,0x00f14704,1,2,true);
    assert(ns_pcnt.control && ns_pcnt.pairs==1);
    // Overflow the ring, not its memory, and retain only the last 64 pairs.
    for(unsigned i=0;i<70;++i){
        cpu.pc=0x3000+i*4;
        ns_process_census_diag_block(cpu.pc,cpu.pc+4,1,2,false);
        cpu.pc+=4;
        ns_process_census_diag_block(cpu.pc-4,cpu.pc,1,2,true);
    }
    assert(ns_pcnt.blocks==71 && ns_pcnt.pairs==71 && ns_pcnt.ring[6].id==71);
    cpu.regs.gpr[1]=0x6000;cpu.regs.gpr[24]=0x5002;cpu.regs.gpr[8]=2;
    mem[0x5000]=0xa9;mem[0x5001]=0xc9;
    memset(mem+0x6000,0,0x120);mem[0x6006]=0xe0;mem[0x6007]=0x5c;
    mem[0x6014]=0x13;mem[0x6018]=0x12;
    mem[0x6114]=0x3f;mem[0x6115]=0x7f;mem[0x6116]=0xde;mem[0x6117]=0xb0;
    const CPU cpu_before=cpu;
    uint8 memory_before[sizeof mem];memcpy(memory_before,mem,sizeof mem);
    cpu.pc=0x680d4e48;
    ns_process_census_diag_instruction(cpu.pc,0x807f0720,2,false);
    assert(ns_pcnt.sealed && ns_pcnt.frame_valid && !ns_process_census_native_diag_active);
    assert(cpu.pc==0x680d4e48 && !memcmp(&cpu.regs,&cpu_before.regs,sizeof cpu.regs));
    assert(!memcmp(mem,memory_before,sizeof mem)); // observers only read guest state

    reset();ns_process_census_native_diag_active=true;cpu.pc=0x4000;
    ns_process_census_diag_block(0x4000,0x4004,1,2,false);
    ns_process_census_diag_block(0x4004,0x4008,1,2,true);
    assert(!ns_pcnt.control && ns_pcnt.unpaired==1); // wrong block cannot pair
    cpu.regs.gpr[1]=0x6000;cpu.regs.gpr[24]=0x5002;mismatch=true;
    ns_pcdiag_native_syserror(ns_pcdiag_row(0x680d4e48,0x807f0720,2,false));
    assert(ns_pcnt.sealed && !ns_pcnt.frame_valid);

    reset();ns_process_census_native_diag_active=true;
    cpu.regs.gpr[1]=0xfffffff0;cpu.regs.gpr[24]=1;
    ns_pcdiag_native_syserror(ns_pcdiag_row(0x680d4e48,0x807f0720,2,false));
    assert(!ns_pcnt.frame_valid && reads==2); // no wrapped F+0x110 read

    reset();ns_process_census_native_diag_active=true;ns_pcnt.blocks=32768;
    ns_process_census_diag_block(0x4000,0x4004,1,2,false);
    assert(ns_pcnt.sealed && ns_pcnt.blocks==32768 && !ns_process_census_native_diag_active);
    puts("fault-recorder: ALL OK (offline CPU/memory doubles only)");
}
'''
        path = Path(self.temp.name) / "fault.cpp"
        path.write_text(source)
        binary = path.with_suffix("")
        subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-Werror",
                        "-I", str(ROOT / "src/include"), str(path), "-o", str(binary)],
                       check=True, timeout=120)
        result = subprocess.run([str(binary)], check=True, capture_output=True, text=True, timeout=30)
        self.assertIn("fault-recorder: ALL OK", result.stdout)
        self.assertIn("AF0_STORE_PAIR", result.stderr)
        self.assertIn("before=0000 before_equal=1 after=0002 after_equal=1", result.stderr)
        self.assertIn("STORE_UNPAIRED-UNMEASURED", result.stderr)
        self.assertIn("WINDOW_END seq=1 kind=1 why=first-AF0-0002-pair", result.stderr)
        self.assertEqual(result.stderr.count("reason=AF0-and-poison-captured"), 2)
        self.assertEqual(result.stderr.count("why=cap-test instructions="), 3)
        self.assertIn("program_entry=1 predecessor_join=1 prior_pc=6806e604 prior_op=0fff0001", result.stderr)
        self.assertIn("what=EXIT_CONTROL id=1 depth=2 paired=1", result.stderr)
        self.assertIn("cause_valid=1 cause=12 native_pc_valid=1 native_pc=3f7fdeb0", result.stderr)
        self.assertIn("rows=64 control_pair=1 frame_valid=1", result.stderr)
        self.assertIn("tail_span=0 tail_equal=0 cause_valid=0", result.stderr)
        self.assertIn("why=block-cap-UNMEASURED", result.stderr)
        for selector, name in ((0x37, "GetCurrentProcess"), (0x38, "GetNextProcess"),
                               (0x39, "GetFrontProcess"), (0x3a, "GetProcessInformation")):
            self.assertIn(f"selector={selector:04x} api={name}", result.stderr)
            self.assertIn(f"status=SNAPSHOT selector={selector:04x}", result.stderr)

    def test_guest_owned_thunks_and_memory_manager_status(self):
        # Independently assembled/disassembled with GNU m68k-elf binutils.
        # The production fixture also executes these bytes with exact bounds,
        # stack balance, A2 preservation and allocation/disposal failure cases.
        expected = {
            "GUEST-QUERY": "2f0a2448720520fca5a5a5a551c9fff8204a3f3c80002f083f3c0037a88f301f221a241a261a281a2a1a2c1a245f4e75",
            "GUEST-ALLOC": "a71e323802204e75",
            "GUEST-DISPOSE": "a01f323802204e75",
        }
        actual = dict(line.split() for line in self.output.splitlines() if line.startswith("GUEST-"))
        self.assertEqual(actual, expected)
        refused = self.trace.split("BEGIN nonce=entry-query-refused ", 1)[1].split("END nonce=entry-query-refused ", 1)[0]
        self.assertIn("QUERY_REFUSED", refused)
        self.assertNotIn("QUERY_RETURN", refused)
        self.assertIn("DISPOSE_RETURN", refused)
        unauth = self.trace.split("BEGIN nonce=entry-query-unauthenticated ", 1)[1].split("END nonce=entry-query-unauthenticated ", 1)[0]
        self.assertIn("QUERY_RETURN", unauth)
        self.assertIn("observer_authenticated=0", unauth)
        self.assertIn("DISPOSE_RETURN", unauth)


    def test_full_guest_owned_assembly_exports_and_receipts(self):
        # Assembled independently with m68k-elf-as -m68020 and disassembled with
        # m68k-elf-objdump. The C++ executor checks bounded memory, stack and A2.
        expected = {
            "00000037": "2f0a2448723b20fca5a5a5a551c9fff841ea00103f3c80002f083f3c0037a88f301f245f4e75",
            "00000038": "2f0a2448723b20fca5a5a5a551c9fff841ea00102082214300043f3c80002f083f3c0038a88f301f245f4e75",
            "00000039": "2f0a2448723b20fca5a5a5a551c9fff841ea00103f3c80002f0870ff2f003f3c0039a88f301f245f4e75",
            "0000003a": "2f0a2448723b20fca5a5a5a551c9fff841ea001020822143000443ea002022bc0000003c41ea00602348000441ea00902348003841ea00103f3c80002f082f093f3c003aa88f301f245f4e75",
        }
        actual = dict(line.split()[1:] for line in self.output.splitlines() if line.startswith("FULL-THUNK "))
        self.assertEqual(actual, expected)
        self.assertIn("FULL-EXPORT 22182418261828182a182c184e75", self.output)
        result = json.loads(next(line[len("FULL-RESULT "):] for line in self.output.splitlines() if line.startswith("FULL-RESULT ")))
        self.assertTrue(result["complete"])
        self.assertEqual(result["current"]["psn"], [0, 100])
        self.assertEqual(result["front"]["psn"], [0, 101])
        self.assertEqual(result["reason"], "end-of-list")
        self.assertEqual(result["guestBuffer"], {
            "mode": "guest-owned-full", "ptrHex": "00060000", "size": 240,
            "allocationReturned": True, "allocationErr": 0, "spanValid": True,
            "queryCalls": 7, "exportChunks": 70, "guardsValid": True,
            "disposalAttempted": True, "disposalReturned": True, "disposalErr": 0,
            "dserrBefore": 0, "dserrAfter": 0,
        })
        self.assertEqual(result["processes"][0]["name"], "Finder")
        self.assertEqual(result["processes"][0]["appSpec"]["vRefNum"], -1)
        refused = self.trace.split("BEGIN nonce=entry-full-refused ")[1:]
        self.assertEqual(len(refused), 4)
        for block in refused:
            window = block.split("END nonce=entry-full-refused ", 1)[0]
            selector = re.search(r"QUERY_REFUSED selector=([0-9a-f]{4})", window).group(1)
            self.assertNotRegex(window, rf"(?:CALL|RETURN) n=\d+ selector={selector} ")
            self.assertIn("DISPOSE_RETURN", window)
        unauthenticated = self.trace.split("BEGIN nonce=entry-full-unauthenticated ")[1:]
        self.assertEqual(len(unauthenticated), 4)
        for block in unauthenticated:
            window = block.split("END nonce=entry-full-unauthenticated ", 1)[0]
            call = re.search(r"RETURN n=(\d+) selector=[0-9a-f]{4} err=0 a2=00000000 observer_requested=1 observer_authenticated=0", window)
            self.assertIsNotNone(call)
            self.assertNotIn(f"EXPORT_CALL n={call.group(1)} ", window)
            self.assertIn("DISPOSE_RETURN", window)
        # Refusals must retain the owned pointer's disposal receipt before END.
        for nonce in ("full-guard", "full-export", "full-info", "full-api", "full-dispose", "full-af0", "full-missing-front", "full-af0-unreadable-after", "full-first-fail-guard", "full-first-fail-dispose"):
            blocks = self.trace.split(f"BEGIN nonce={nonce} ")[1:]
            self.assertTrue(blocks)
            for block in blocks:
                window = block.split(f"END nonce={nonce} ", 1)[0]
                self.assertIn("DISPOSE_CALL", window)
                self.assertIn("DISPOSE_RETURN", window)
                self.assertIn("complete=0", window)
        unreadable_before = json.loads(next(line[len("UNREADABLE-BEFORE "):] for line in self.output.splitlines() if line.startswith("UNREADABLE-BEFORE ")))
        self.assertEqual(unreadable_before["reason"], "guest-full-dserr-unreadable-before")
        self.assertIsNone(unreadable_before["guestBuffer"]["dserrBefore"])
        self.assertIsNone(unreadable_before["guestBuffer"]["dserrAfter"])
        unreadable_after = json.loads(next(line[len("UNREADABLE-AFTER "):] for line in self.output.splitlines() if line.startswith("UNREADABLE-AFTER ")))
        self.assertEqual(unreadable_after["reason"], "guest-full-dserr-unreadable-after")
        self.assertEqual(unreadable_after["guestBuffer"]["dserrBefore"], 0)
        self.assertIsNone(unreadable_after["guestBuffer"]["dserrAfter"])
        self.assertIn("af0_before=unreadable af0_after=unreadable complete=0 reason=guest-full-dserr-unreadable-before", self.trace)
        self.assertIn("af0_before=0000 af0_after=unreadable complete=0 reason=guest-full-dserr-unreadable-after", self.trace)


    def test_optional_dialog_text_production_adapter_and_transport(self):
        # Same maintained observer owner. Real production headers/serializer run
        # against the returning instruction/trap double, never an emulator boot.
        output = {}
        for source in ("ui_dialog_text_test.cpp", "ui_dialog_text_transport_test.cpp"):
            binary = Path(self.temp.name) / source.removesuffix(".cpp")
            subprocess.run([
                "c++", "-std=c++17", "-Wall", "-Wno-unused-function", "-Wno-unused-variable",
                "-I", str(ROOT / "src/uitest"), "-I", str(ROOT / "src"),
                "-I", str(ROOT / "src/include"), str(ROOT / "src" / source), "-o", str(binary),
            ], check=True, timeout=60)
            output[source] = subprocess.run([str(binary)], check=True, text=True,
                                            capture_output=True, timeout=15).stdout
        self.assertIn("dialog-text: ALL OK", output["ui_dialog_text_test.cpp"])
        self.assertIn("dialog-text transport: ALL OK", output["ui_dialog_text_transport_test.cpp"])
        actual = {"variants": {}}
        for line in output["ui_dialog_text_test.cpp"].splitlines():
            for name, prefix in (("single", "SCHEMA "), ("split", "ACTUAL-SPLIT ")):
                if line.startswith(prefix):
                    actual[name] = json.loads(line[len(prefix):])
            if line.startswith("VARIANT "):
                _, name, body = line.split(" ", 2)
                actual["variants"][name] = json.loads(body)
        fixture = json.loads((ROOT / "e2e/tests/fixtures/ui-dialog-text-schema.json").read_text())
        self.assertEqual(actual, fixture, "Python consumer fixture must equal actual producer output")
        # Independently assembled with m68k-elf-as -m68000; reproducible source
        # is ui_dialog_text_thunks_test.s. CI does not require a cross assembler.
        expected = {'init': '7200323c008f20fca5a5a5a551c9fff84e75', 'item': '2f0a2448357ca5a50210257ca5a5a5a50214257ca5a5a5a50218257ca5a5a5a5021c2f023f0341ea02102f0841ea02142f0841ea02182f08a98d245f4e75', 'size': 'a025323802204e75', 'text': '43e80100323c003f22fca5a5a5a551c9fff82f0241e801002f08a9904e75'}
        thunks = dict(line.split()[1:] for line in output["ui_dialog_text_test.cpp"].splitlines()
                      if line.startswith("THUNK "))
        self.assertEqual(thunks, expected)


if __name__ == "__main__":
    unittest.main()
