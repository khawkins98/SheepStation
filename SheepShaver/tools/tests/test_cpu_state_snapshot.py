"""CPU-owned snapshot mailbox and production RPC adapter failure controls."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
CPU = ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"

# HANG BOUND, not an assertion. The fixtures spin with std::this_thread::yield() across
# threads, so a starved host (load5 120-190 failed a fixed 10 s) stretches them with
# nothing wrong; nothing here claims the snapshot is fast. A genuine deadlock still
# fails at this bound instead of hanging the suite.
HANG_S = 120

class CpuStateSnapshotTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="cpu-state-snapshot-")
        cls.directory = Path(cls.tmp.name)
        source = CPU.read_text()
        start = source.index("static ns_cpu_snapshot::Mailbox s_cpu_state_snapshot;")
        # Stop at the last adapter function, independent of which dispatcher helpers follow it.
        json_adapter = source.index('extern "C" void ns_cpu_state_snapshot_json(', start)
        end = source.index("\n}\n", json_adapter) + 2
        adapter = source[start:end]
        rpc = (ROOT / "src/Unix/rpc_server.cpp").read_text()
        start = rpc.index("static int ns_rpc_handle_cpu_state_snapshot(")
        end = rpc.index("\n}\n", start) + 2
        handler = rpc[start:end]
        fixture = r"""
#include "ns_cpu_state_snapshot.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <thread>
#include <chrono>
#include <string>
#define __APPLE__ 1
#define __MACH__ 1
using mach_vm_size_t = uint64_t;
using mach_vm_address_t = uint64_t;
#define KERN_SUCCESS 0
static int mach_task_self() { return 1; }
static uint64_t NATMEM_OFFSET = 0x400000000000ULL;
static uint64_t ns_m18_natmem_emu_base = 0x440000000000ULL;
static unsigned ns_m18_vm_shadow_active_flag = 1;
static int mode;
static std::thread writer;
static unsigned reads;
static unsigned exception_trigger_calls;
static void ns_m18_exit_exception_cpu_snapshot_request() { ++exception_trigger_calls; }
struct rpc_connection_t {};
enum { RPC_TYPE_INVALID=0, RPC_TYPE_STRING=1, RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH=-1 };
static std::string reply;
static int rpc_method_get_no_args(rpc_connection_t*) { return mode==8 ? -1 : 0; }
static int rpc_method_send_reply(rpc_connection_t*,int,const char *json,int) { reply=json; return 0; }
static int mach_vm_read_overwrite(int,uint64_t address,uint64_t n,uint64_t out,uint64_t *copied) {
    assert(n == 4 && (address == NATMEM_OFFSET + 0x16a || address == ns_m18_natmem_emu_base + 0x16a));
    ++reads;
    if (mode == 4 && reads == 2) { *copied = 0; return 5; }
    uint32_t value = address < ns_m18_natmem_emu_base ? 0x12345678 : 0xabcdef01;
    if (mode == 5 && reads == 4) ++value;
    *(uint32_t *)(uintptr_t)out = __builtin_bswap32(value); *copied = 4; return 0;
}
static const auto reader_thread = std::this_thread::get_id();
static int fixture_clock(clockid_t id, struct timespec *t) {
    if (mode == 6 && std::this_thread::get_id() != reader_thread) return -1;
    const int result = clock_gettime(id,t);
    if (mode == 7 && std::this_thread::get_id() != reader_thread) ++t->tv_sec;
    return result;
}
#define clock_gettime fixture_clock
struct powerpc_registers {
    uint32_t pc,msr,srr0,srr1,dar,dsisr,lr,ctr,gpr[32];
};
""" + adapter + handler + r"""
extern "C" int ns_request_cpu_state_snapshot(void) {
    if (mode == 2) return 0;
    if (mode == 3) return 1; // CPU never services its wake
    writer = std::thread([] {
        powerpc_registers r = {};
        r.pc=0xce8e48; r.msr=0x1030; r.srr0=0x1000; r.srr1=0x2030;
        r.dar=0x6805fff8; r.dsisr=0x40000000; r.lr=0x1234; r.ctr=0x5678;
        for(unsigned i=0;i<32;++i) r.gpr[i]=0x1000+i;
        ns_cpu_state_snapshot_poll(&r,(void *)0x12340000,2);
    });
    return 1;
}
static void mailbox_control() {
    using namespace ns_cpu_snapshot;
    Mailbox m; Value out = {};
    assert(!m.claim() && !m.take(out));
    assert(m.request()==1 && !m.request()); m.cancel();
    assert(!m.claim() && m.request()==2 && m.claim());
    m.writer_value().gpr[3]=0x2337; m.cancel();
    assert(!m.request() && !m.take(out)); m.complete();
    assert(m.request()==3 && m.claim()); m.writer_value().pc=0xf24524; m.complete();
    assert(!m.request() && m.take(out) && out.request==3 && out.pc==0xf24524);
    assert(out.gpr[3]==0); // cancelled response cannot leak into a newer request
    assert(m.request()==4 && m.claim()); m.complete(); m.cancel(); assert(!m.take(out));
    Mailbox concurrent;
    std::atomic<bool> stop{false};
    std::thread cpu([&] { while(!stop.load()) if(concurrent.claim()) {
        auto &v=concurrent.writer_value(); v.pc=uint32_t(v.request);
        for(unsigned i=0;i<32;++i)v.gpr[i]=v.pc+i;
        concurrent.complete();
    }});
    unsigned answered=0, cancelled=0;
    for(unsigned i=0;i<2000;++i) {
        uint64_t id=0; while(!(id=concurrent.request())) std::this_thread::yield();
        if(i%2) { concurrent.cancel(); ++cancelled; continue; }
        while(!concurrent.take(out)) std::this_thread::yield();
        assert(out.request==id && out.pc==id);
        for(unsigned j=0;j<32;++j)assert(out.gpr[j]==uint32_t(id)+j);
        ++answered;
    }
    stop=true;cpu.join();assert(answered==1000 && cancelled==1000);
}
int main(int argc,char **argv) {
    assert(argc==2); mode=atoi(argv[1]); mailbox_control();
    rpc_connection_t connection;
    int status=ns_rpc_handle_cpu_state_snapshot(&connection);
    if(writer.joinable()) writer.join();
    if(mode==8) {
        assert(status==RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH && !exception_trigger_calls && !reads && reply.empty());
        puts("{\"status\":\"ARGUMENT_MISMATCH\"}");
    } else {
        assert(status==0 && exception_trigger_calls==1);
        puts(reply.c_str());
    }
    if(mode==2 || mode==3) { assert(!s_cpu_state_snapshot.claim()); assert(s_cpu_state_snapshot.request()!=0); s_cpu_state_snapshot.cancel(); }
    return 0;
}
"""
        cpp = cls.directory / "fixture.cpp"
        cpp.write_text(fixture)
        cls.binary = cls.directory / "fixture"
        compiled = subprocess.run([
            "c++", "-std=c++17", "-pthread", "-Wall", "-Wextra", "-Werror",
            "-I" + str(ROOT / "src/include"), str(cpp), "-o", str(cls.binary)],
            capture_output=True, text=True, timeout=120)
        if compiled.returncode:
            raise RuntimeError(f"snapshot fixture compilation failed:\n{compiled.stderr}")

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_fixture(self, mode=1, gate="1"):
        env = dict(os.environ)
        if gate is None:
            env.pop("NS_M18_2337_CPU_SNAPSHOT", None)
        else:
            env["NS_M18_2337_CPU_SNAPSHOT"] = gate
        result = subprocess.run([str(self.binary), str(mode)], env=env,
                                capture_output=True, text=True, timeout=HANG_S, check=True)
        return json.loads(result.stdout)

    def test_rpc44_bad_arguments_refuse_before_snapshot_or_exception_trigger(self):
        self.assertEqual(self.run_fixture(8), {"status": "ARGUMENT_MISMATCH"})

    def test_rpc44_actual_wire_refuses_arguments_before_json_and_preserves_connection(self):
        # Reuse the socket transport helpers, but compile the actual RPC44 handler
        # and shared parser/dispatcher. The JSON producer edge records entry only.
        import test_rpc_optional_arg as framing
        rpc = (ROOT / "src/Unix/rpc_server.cpp").read_text()
        start = rpc.index("static int ns_rpc_handle_cpu_state_snapshot(")
        handler = rpc[start:rpc.index("\n}\n", start) + 2]
        prefix = framing.TEST_CPP.split("int main() {")[0]
        edge = r'''
static std::atomic<unsigned> cpu_json_calls{0};
extern "C" void ns_cpu_state_snapshot_json(char *buf,int size) {
    ++cpu_json_calls; snprintf(buf,size,"{\"status\":\"DISABLED\"}");
}
'''
        driver = r'''
int main() {
    int sv[2]; assert(socketpair(AF_UNIX,SOCK_STREAM,0,sv)==0);
    rpc_connection_t *srv=(rpc_connection_t*)calloc(1,sizeof(rpc_connection_t));
    srv->type=RPC_CONNECTION_SERVER; srv->status=RPC_STATUS_IDLE;
    srv->socket=sv[0]; srv->server_socket=-1;
    const rpc_method_descriptor_t methods[]={{RPC_METHOD_CPU_STATE_SNAPSHOT,ns_rpc_handle_cpu_state_snapshot}};
    assert(rpc_method_add_callbacks(srv,methods,1)==RPC_ERROR_NO_ERROR);
    std::vector<int> results;
    std::thread server([&] { for(unsigned i=0;i<5;i++) results.push_back(rpc_dispatch(srv)); });
    for(unsigned i=0;i<3;i++) {
        send_i32(sv[1],RPC_MESSAGE_START); send_i32(sv[1],RPC_METHOD_CPU_STATE_SNAPSHOT);
        if(i==0) { send_i32(sv[1],RPC_TYPE_INT32); send_i32(sv[1],42); }
        if(i==1) send_string_arg(sv[1],"unexpected");
        if(i==2) {
            send_i32(sv[1],RPC_TYPE_ARRAY); send_i32(sv[1],RPC_TYPE_CHAR); send_i32(sv[1],4);
            send_bytes(sv[1],"abcd",4);
        }
        send_i32(sv[1],RPC_MESSAGE_END);
        assert(recv_i32(sv[1])==RPC_MESSAGE_FAILURE && cpu_json_calls==0);
    }
    for(unsigned i=1;i<=2;i++) {
        send_i32(sv[1],RPC_MESSAGE_START); send_i32(sv[1],RPC_METHOD_CPU_STATE_SNAPSHOT);
        send_i32(sv[1],RPC_MESSAGE_END);
        assert(expect_ok_reply(sv[1])=="{\"status\":\"DISABLED\"}" && cpu_json_calls==i);
    }
    server.join(); assert(results.size()==5);
    for(unsigned i=0;i<5;i++) assert(results[i]==(i<3?RPC_MESSAGE_FAILURE:RPC_METHOD_CPU_STATE_SNAPSHOT));
    close(sv[1]); close(sv[0]); free(srv);
}
'''
        wire = self.directory / "wire"
        wire.mkdir(exist_ok=True)
        (wire / "sysdeps.h").write_text(framing.SYSDEPS_H)
        (wire / "debug.h").write_text(framing.DEBUG_H)
        shutil.copy2(framing.RPC_CPP, wire / "rpc_unix.cpp")
        shutil.copy2(framing.RPC_DIR / "rpc.h", wire / "rpc.h")
        for name, body in (("actual", handler), ("unsafe-old-parser", handler.replace(
                "rpc_method_get_no_args(conn)", "rpc_method_get_args(conn, RPC_TYPE_INVALID)"))):
            with self.subTest(implementation=name):
                cpp, binary = wire / (name + ".cpp"), wire / name
                cpp.write_text(prefix + edge + body + driver)
                built = subprocess.run(["c++", "-std=c++17", "-pthread", "-I", str(wire),
                    str(cpp), "-o", str(binary)],
                    capture_output=True, text=True, timeout=30)
                self.assertEqual(built.returncode, 0, built.stderr)
                result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=10)
                if name == "actual":
                    self.assertEqual(result.returncode, 0, result.stderr)
                else:
                    self.assertNotEqual(result.returncode, 0)

    def test_strict_default_off(self):
        for gate in (None, "", "0", "true", "01", "1x", " 1"):
            with self.subTest(gate=gate):
                self.assertEqual(self.run_fixture(gate=gate), {"status": "DISABLED"})

    def test_cpu_owned_response(self):
        r = self.run_fixture()
        self.assertEqual((r["status"],r["request"],r["cpu"],r["depth"]),
                         ("CAPTURED",1,"12340000",2))
        self.assertEqual(r["pc"], "00ce8e48")
        self.assertEqual(r["gpr"], [f"{0x1000+i:08x}" for i in range(32)])
        self.assertEqual(r["primary_ticks"]["first"], "12345678")
        self.assertEqual(r["emulator_ticks"]["first"], "abcdef01")
        self.assertTrue(r["clock_ok"] and r["shadow"])
        self.assertTrue(r["primary_ticks"]["consistent"])

    def test_uninitialized_and_unserviced_are_unavailable(self):
        for mode, reason in ((2,"cpu-not-initialized"),(3,"timeout")):
            r = self.run_fixture(mode)
            self.assertEqual((r["status"], r["reason"]), ("UNAVAILABLE",reason))
            self.assertTrue(r["no_live_fallback"])
            self.assertNotIn("pc", r)

    def test_cpu_capture_clock_failure_is_unavailable(self):
        r = self.run_fixture(6)
        self.assertEqual((r["status"],r["reason"]),
                         ("UNAVAILABLE","cpu-capture-clock-or-bound"))
        self.assertNotIn("pc",r)

    def test_cpu_capture_outside_request_window_is_unavailable(self):
        r = self.run_fixture(7)
        self.assertEqual((r["status"],r["reason"]),
                         ("UNAVAILABLE","cpu-capture-clock-or-bound"))
        self.assertNotIn("pc",r)

    def test_failed_tick_read_is_not_consistent(self):
        r = self.run_fixture(4)
        self.assertEqual(r["status"], "CAPTURED")
        self.assertFalse(r["primary_ticks"]["second_ok"])
        self.assertFalse(r["primary_ticks"]["consistent"])

    def test_native_poll_wake_and_default_off_emission(self):
        text = (ROOT / "src/kpx_cpu/src/cpu/jit/aarch64/ppc-jit.cpp").read_text()
        start = text.index("void emit_entry_spcflags_poll(")
        end = text.index("\n}\n", start) + 2
        function = text[start:end]
        fixture = r"""
#include <assert.h>
#include <stdint.h>
#include <stddef.h>
static uint32_t code[128];
struct A64EmitContext { uint32_t *code_ptr; };
struct JitCompilerState { A64EmitContext emit; };
static bool armed;
static bool jit_profile_enabled=false, s_sfx_queue_probe_enabled=false, s_arena_pin_active=false, s_r1r2_pin_active=false;
static const unsigned RTMP0=9, RSTATE=20, PPCR_SPCFLAGS=1056, PPCR_PC=0;
static const uint32_t NS_NK_INTEGRITY_LIVE_BEGIN=0x12345678;
static void emit32(JitCompilerState &jit, uint32_t x) { *jit.emit.code_ptr++=x; }
static bool pc_sample_enabled() { return false; }
static void emit_pc_sample(JitCompilerState &, uint32_t) {}
static void emit_arena_pin_flush(JitCompilerState &, bool = true) {}
static void emit_r1r2_pin_flush(JitCompilerState &) {}
static void emit_r1r2_pin_preload(JitCompilerState &) {}
static void emit_fgap_count(JitCompilerState &, unsigned) {}  // #2967 census codegen; default off emits nothing
static void a64_ldr_w_imm(A64EmitContext &emit, unsigned rt,unsigned rn,unsigned off) { *emit.code_ptr++ = (0xb9400000 | ((off/4)<<10) | (rn<<5) | rt); }
static void a64_str_w_imm(A64EmitContext &emit, unsigned rt,unsigned rn,unsigned off) { *emit.code_ptr++ = (0xb9000000 | ((off/4)<<10) | (rn<<5) | rt); }
static void emit_load_imm32(JitCompilerState &jit, unsigned rt,int32_t value) { emit32(jit, 0x52800000 | ((value&0xffff)<<5) | rt); }
static void emit_load_imm64(JitCompilerState &jit, unsigned,uint64_t) { emit32(jit, 0); }
static void emit_bare_epilogue(JitCompilerState &jit) { emit32(jit, 0xd65f03c0); }
static void a64_blr(A64EmitContext &emit, unsigned) { *emit.code_ptr++ = 0; }
static bool ns_cpu_state_snapshot_enabled() { return armed; }
static bool ns_virt_tick_armed() { return false; }
static bool ns_guest_clock_armed() { return false; }
static bool ns_virt_events_armed() { return false; }
static bool ns_cpu_pace_armed() { return false; }
static bool ns_nk_integrity_enabled() { return false; }
static uint32_t *ns_nk_integrity_request_word_address() { return code; }
static void ns_nk_integrity_safe_boundary() {}
static void ns_nk_integrity_instruction_jit() {}
""" + function + r"""
int main() {
    JitCompilerState jit{};
    jit.emit.code_ptr=code;armed=false;emit_entry_spcflags_poll(jit, 0xce8e48);
    unsigned off_count=jit.emit.code_ptr-code; uint32_t off[128];
    for(unsigned i=0;i<off_count;++i)off[i]=code[i];
    jit.emit.code_ptr=code;armed=true;emit_entry_spcflags_poll(jit, 0xce8e48);
    assert(unsigned(jit.emit.code_ptr-code)==off_count+1);
    uint32_t branch=code[1];
    assert((branch&0xfff8001f)==(0x37000000|(10u<<19)|RTMP0));
    unsigned target=1+((branch>>5)&0x3fff);
    assert(target<off_count+1 && (code[target]&0xff800000)==0x52800000);
    // Only the optional wake is inserted; body and return words stay equal.
    assert(code[0]==off[0]);
    for(unsigned i=1;i<off_count;++i)assert(code[i+1]==off[i]);
}
"""
        cpp = self.directory / "emitter.cpp"
        binary = self.directory / "emitter"
        cpp.write_text(fixture)
        compiled = subprocess.run(["c++", "-std=c++17", str(cpp), "-o", str(binary)],
                                  capture_output=True, text=True, timeout=120)
        self.assertEqual(compiled.returncode, 0, compiled.stderr)
        subprocess.run([str(binary)], check=True, capture_output=True, timeout=HANG_S)

    def test_changed_tick_pair_is_not_consistent(self):
        r = self.run_fixture(5)
        self.assertTrue(r["emulator_ticks"]["second_ok"])
        self.assertFalse(r["emulator_ticks"]["consistent"])

if __name__ == "__main__":
    unittest.main()
