"""Compile actual observer/dispatch/host-create bodies; no ROM, GUI or disk image."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
INC = ROOT / "SheepShaver/src/include"
EXTFS = ROOT / "SheepShaver/src/extfs.cpp"


def body(text, signature):
    start = text.index(signature)
    opening = text.index("{", start)
    depth = 1
    at = opening + 1
    while depth:
        depth += (text[at] == "{") - (text[at] == "}")
        at += 1
    return text[start:at]


def fixture():
    s = EXTFS.read_text()
    enums = "\n".join(re.findall(r"enum\s*\{.*?\};", (INC / "macos_util.h").read_text(encoding="latin1"), re.S))
    enums += "\n" + "\n".join(re.findall(r"enum\s*\{.*?\};", (INC / "extfs_defs.h").read_text(), re.S))
    globals_ = s[s.index('#include "extfs_save_trace.h"'):s.index('#define DEBUG 0')]
    op = (ROOT / 'SheepShaver/src/emul_op.cpp').read_text()
    op = op[op.index('case OP_EXTFS_HFS: {'):op.index('case OP_VOLUME_MOUNT:', op.index('case OP_EXTFS_HFS: {'))]
    return PRELUDE + enums + STUBS + globals_ + '\n' + body(s, 'static uint32 extfs_hfs_pb_extent(') + '\n' + s[s.index('static int save_trace_name('):s.index('// Main dispatch routine\nint16 ExtFSHFS')] + '\n' + body(s, 'static int16 get_current_dir(') + '\n' + body(s, 'static int16 fs_create(') + '\n' + 'void invoke(M68kRegisters *r) { switch (1) { ' + op + ' } }\n' + MAIN

PRELUDE = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
using uint8=uint8_t; using uint16=uint16_t; using uint32=uint32_t;
using uint64=uint64_t; using int16=int16_t; using int32=int32_t;
#define FOURCC(a,b,c,d) ((uint32(a)<<24)|(uint32(b)<<16)|(uint32(c)<<8)|uint32(d))
#define D(x)
#define EXTFS_SITE(x) 0
#define NS_HLE_SITE(x) 0
#define VMGB_ACCESS_READ 1
#define VMGB_ACCESS_WRITE 2
#define VMGB_ACCESS_READWRITE 3
"""
STUBS = r"""
#include "extfs_save_trace.h"
struct ExtFSSaveTraceCall { uint32 id, previous, pb; uint16 selector; };
struct M68kRegisters { uint32 d[8]={}, a[8]={}; };
static unsigned char memory[65536];
static std::vector<std::pair<uint32,uint32>> admitted;
static bool deny=false, poison=false, deny_result=false;
static unsigned reads=0;
static bool extfs_fields_ok(int, uint32 a, uint32 n, int) {
    assert(!poison);
    if (deny || uint64(a)+n>sizeof(memory)) return false;
    admitted.push_back({a,n}); return true;
}
static bool hle_guest_fields_ok_access(int site, uint32 a, uint32 n, int access) {
    if (deny_result && a==0x114) return false;
    return extfs_fields_ok(site,a,n,access);
}
static uint8 ReadMacInt8(uint32 a) {
    ++reads; assert(!poison && a<sizeof(memory));
    bool ok=false; for(auto range:admitted) if(a>=range.first && uint64(a)<uint64(range.first)+range.second) ok=true;
    assert(ok); return memory[a];
}
static uint16 ReadMacInt16(uint32 a) { return (ReadMacInt8(a)<<8)|ReadMacInt8(a+1); }
static uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a))<<16)|ReadMacInt16(a+2); }
static void WriteMacInt8(uint32 a,uint8 n) { assert(a<sizeof(memory)); memory[a]=n; }
static void WriteMacInt16(uint32 a,uint16 n) { WriteMacInt8(a,n>>8);WriteMacInt8(a+1,n); }
static void WriteMacInt32(uint32 a,uint32 n) { WriteMacInt16(a,n>>16);WriteMacInt16(a+2,n); }
static const uint32 ROOT_ID=2;
static uint32 fs_data=0x1000;
enum {fsReturn=306,fsDetermineVol=594,fsResolveWDCB=614,fsGetDefaultVol=632};
static int determine_status=dtmvVRefNum, determine_error=0;
static void Execute68k(uint32 pc,M68kRegisters *r) {
    r->d[0]=0x12340000;
    if(pc==fs_data+fsDetermineVol) {r->d[0]|=uint16(determine_error);WriteMacInt16(fs_data+fsReturn,determine_status);}
    else if(pc==fs_data+fsResolveWDCB) {WriteMacInt32(fs_data+fsReturn,0x500);WriteMacInt32(0x500+wdDirID,99);}
    else if(pc==fs_data+fsGetDefaultVol) WriteMacInt32(r->a[0]+ioWDDirID,88);
    else assert(false);
}
static std::function<int16()> handler;
static int16 ExtFSHFS(uint32,uint16,uint32,uint32,int16) { return handler(); }
enum { OP_EXTFS_HFS=1 };
struct FSItem {};
static FSItem item;
static char full_path[8]="PRIVATE";
static int path_result=0, create_result=3, create_errno=0, created=0, closed=0;
static int16 get_item_and_path(uint32,uint32,FSItem *&out) { out=&item; return path_result; }
#define F_OK 0
static int access(const char*,int) { errno=2;return -1; }
static int creat(const char*,int) { ++created;errno=create_errno;return create_result; }
static int close(int) { ++closed;return 0; }
static int16 errno2oserr() { return -errno; }
"""
MAIN = r"""
static std::string control(int action,uint32 token=17,const char *leaf="i") {
    char out[512];ExtFSSaveTraceControl(action,token,leaf,out,sizeof(out));return out;
}
static void prepare(uint16 selector) {
    admitted.clear();deny=poison=deny_result=false;
    WriteMacInt32(0x104,0); // fsid/globals not material to fixture
    WriteMacInt32(0x106,0);WriteMacInt32(0x10a,0x200);
    WriteMacInt16(0x10e,selector);WriteMacInt32(0x110,0x900);
    WriteMacInt32(0x200+ioNamePtr,0x300);WriteMacInt16(0x200+ioVRefNum,-7);
    WriteMacInt8(0x300,1);WriteMacInt8(0x301,'i');
}
int main(int argc,char **argv) {
    assert(argc==2);std::string mode=argv[1];
    if(mode=="off") {
        assert(control(1).find("disabled")!=std::string::npos);
        poison=true;auto call=ExtFSSaveTraceBegin(1,kFSMCreate,0xffffffff,0);assert(!call.id && reads==0);return 0;
    }
    if(mode=="recorder") {
        ns_extfs_save_trace::Recorder rec; char out[512];
        auto now=std::chrono::steady_clock::now();errno=77;
        assert(!rec.control(true,1,1,"../private",out,sizeof(out),now));assert(errno==77);
        assert(rec.control(true,1,17,"i",out,sizeof(out),now));
        assert(rec.host_path_class("/PRIVATE", "/PRIVATE/i")==1);
        assert(rec.host_path_class("/PRIVATE/", "/PRIVATE/sub/i")==1);
        assert(rec.host_path_class("/PRIVATE", "/PRIVATE/tmp")==2);
        assert(rec.host_path_class("/PRIVATE", "/PRIVATE-other/i")==3);
        for(int i=0;i<16;++i) {auto id=rec.begin(1,1,0,now);assert(id);rec.end(id,0,true);}
        assert(!rec.begin(1,1,0,now));
        for(int i=0;i<128;++i) {auto id=rec.begin(2,2,0,now);assert(id);rec.end(id,0,true);}
        assert(!rec.begin(2,2,0,now));
        for(int i=0;i<8;++i) {auto id=rec.begin(3,100+i,0,now);assert(id);rec.end(id,-50,true);}
        assert(!rec.begin(3,100,0,now));assert(!rec.begin(3,200,0,now));
        rec.end(999,0,true);
        rec.control(true,2,17,"",out,sizeof(out),now);
        assert(strstr(out,"\"overflow\":2")&&strstr(out,"\"unmatched\":1"));
        assert(strstr(out,"\"unknown\":8")&&strstr(out,"\"unknown_repeated\":1")&&strstr(out,"\"unknown_overflow\":1"));
        assert(!rec.begin(2,1,0,now+std::chrono::seconds(120)));
        rec.control(true,2,17,"",out,sizeof(out),now+std::chrono::seconds(120));
        assert(strstr(out,"expired")&&errno==77);
        assert(!rec.control(true,1,18,"i",out,sizeof(out),now));assert(strstr(out,"already-used"));return 0;
    }
    if(mode=="unarmed") {poison=true;auto c=ExtFSSaveTraceBegin(1,kFSMCreate,0xffffffff,0);assert(!c.id&&reads==0);return 0;}
    assert(control(1).find("armed")!=std::string::npos);
    if(mode=="invalid") {
        assert(control(1).find("already-used")!=std::string::npos);
        auto wrong=control(2,18);assert(wrong.find("refused")!=std::string::npos&&wrong.find("arrivals")==std::string::npos);return 0;
    }
    prepare(mode=="reset" ? kFSMOpen : kFSMCreate);
    M68kRegisters r;r.a[7]=0x100;
    if(mode=="writeback") handler=[] {deny_result=true;return int16(-43);};
    else if(mode=="reset") handler=[] {save_trace.stop("restart");poison=true;return int16(-1);};
    else if(mode=="nested") handler=[] {
        auto inner=ExtFSSaveTraceBegin(0x900,kFSMClose,0x200,0);assert(inner.id && inner.previous);
        ExtFSSaveTraceEnd(inner,-51,false);assert(save_trace_current==inner.previous);return int16(0);
    };
    else if(mode=="directory") handler=[] {
        admitted.push_back({fs_data,1024});
        uint32 dir=0;
        assert(get_current_dir(0x200,7,dir)==0 && dir==7);
        determine_status=dtmvWDRefNum;assert(get_current_dir(0x200,0,dir)==0&&dir==99);
        determine_status=dtmvDefault;assert(get_current_dir(0x200,0,dir)==0&&dir==88);
        determine_error=-50;dir=0xdead;assert(get_current_dir(0x200,0,dir)==-50&&dir==0xdead);
        return int16(0);
    };
    else if(mode=="create-error") handler=[] {create_result=-1;create_errno=13;return fs_create(0x200,0);};
    else if(mode=="create") handler=[] {return fs_create(0x200,0);};
    else if(mode=="unreadable") {deny=true;auto c=ExtFSSaveTraceBegin(0x900,kFSMCreate,0x200,0);assert(c.id&&reads==0);ExtFSSaveTraceEnd(c,-50,true);return 0;}
    else if(mode=="unknown") {
        poison=true;
        auto c=ExtFSSaveTraceBegin(0x900,0xdead,0xffffffff,0);assert(c.id&&reads==0&&save_trace_current==0);
        ExtFSSaveTraceEnd(c,-50,true);assert(save_trace_current==0);return 0;
    }
    else if(mode=="selectors") {
        for(auto selector:{kFSMCreate,kFSMOpen,kFSMOpenRF,kFSMClose,kFSMWrite,kFSMSetVol,kFSMOpenWD,kFSMGetWDInfo,kFSMRename,kFSMCatMove,kFSMDirCreate,kFSMGetVol,kFSMSetEOF}) {
            for(uint16 variant:{uint16(selector),uint16(selector|kHFSMask)}) {
                prepare(variant);auto c=ExtFSSaveTraceBegin(0x900,variant,0x200,0);assert(c.id);ExtFSSaveTraceEnd(c,0,true);
            }
        }
        return 0;
    } else assert(false);
    if(mode=="reset") {
        // Mapping invalidation after callback: writeback must refuse without read.
        handler=[] {save_trace.stop("restart");deny_result=true;poison=true;return int16(0);};
    }
    errno=77;invoke(&r);assert(save_trace_current==0);
    if(mode=="create-error") assert(created==1 && closed==0 && errno==13);
    if(mode=="create") assert(created==1 && closed==1);
    poison=false;control(3);return 0;
}
"""


class ExtFSSaveTraceTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix="extfs-save-trace-")
        cls.work = Path(cls.tmp.name)
        source = cls.work / "fixture.cpp"
        source.write_text(fixture())
        cls.exe = cls.work / "fixture"
        result = subprocess.run(["c++", "-std=c++17", "-Wall", "-Wextra", "-pthread", "-I", str(INC), str(source), "-o", str(cls.exe)], capture_output=True, text=True, timeout=60)
        if result.returncode:
            raise AssertionError(result.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_case(self, mode, enabled="1"):
        env = dict(os.environ, NS_EXTFS_SAVE_TRACE=enabled)
        result = subprocess.run([str(self.exe), mode], env=env, capture_output=True, text=True, timeout=10)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("PRIVATE", result.stderr)
        return result.stderr

    def test_literal_gate_has_no_guest_reads_or_trace(self):
        for gate in ["", "0", "true", "01"]:
            self.assertEqual(self.run_case("off", gate), "")

    def test_enabled_but_unarmed_has_no_reads(self):
        self.assertEqual(self.run_case("unarmed"), "")

    def test_budgets_expiry_one_shot_errno_and_unmatched(self):
        trace = self.run_case("recorder")
        self.assertEqual(trace.count(" entry "), 152)
        self.assertIn("reason=expiry", trace)

    def test_nested_actual_emulop_pairs_and_restores_context(self):
        trace = self.run_case("nested")
        self.assertIn("id=2 parent=1", trace)
        self.assertIn("id=2 result=-51 writeback=0", trace)
        self.assertIn("id=1 result=0 writeback=1", trace)

    def test_actual_writeback_refusal_is_paired(self):
        self.assertIn("result=-43 writeback=0", self.run_case("writeback"))

    def test_restart_blocks_post_callback_guest_sampling(self):
        self.assertIn("result=0 writeback=0", self.run_case("reset"))

    def test_actual_create_records_host_result_preserving_errno(self):
        self.assertIn("kind=host-creat a=1 b=0", self.run_case("create"))
        trace = self.run_case("create-error")
        self.assertIn("kind=host-creat a=0 b=13", trace)
        self.assertIn("result=-13", trace)

    def test_actual_volume_directory_resolution_and_failed_validity(self):
        trace = self.run_case("directory")
        self.assertIn("kind=directory a=0 b=1 c=99", trace)
        self.assertIn("kind=directory a=0 b=1 c=88", trace)
        self.assertIn("kind=directory a=-50 b=0 c=0", trace)

    def test_selector_spans_and_unreadable_pb(self):
        self.run_case("selectors")
        self.assertIn("kind=pb-unreadable", self.run_case("unreadable"))

    def test_unsafe_admission_and_post_reset_mutations_are_rejected(self):
        original = fixture()
        before = ('if (extent && ((uint64)pb + extent > UINT64_C(0x100000000) ||\n'
                  '        !extfs_fields_ok(EXTFS_SITE(HFS_PB), pb, extent, VMGB_ACCESS_READ))) {')
        self.assertIn(before, original)
        variants = [
            (original.replace(before, 'if (false) {', 1), 'unreadable'),
            (original.replace('length && save_trace.may_sample(call.id) &&', 'length &&', 1), 'reset'),
        ]
        for index, (text, mode) in enumerate(variants):
            source = self.work / f'mutant-{index}.cpp'; source.write_text(text)
            exe = self.work / f'mutant-{index}'
            build = subprocess.run(['c++', '-std=c++17', '-pthread', '-I', str(INC), str(source), '-o', str(exe)], text=True, capture_output=True, timeout=60)
            self.assertEqual(build.returncode, 0, build.stderr)
            result = subprocess.run([str(exe), mode], env=dict(os.environ, NS_EXTFS_SAVE_TRACE='1'), capture_output=True, text=True, timeout=10)
            self.assertNotEqual(result.returncode, 0, 'Unsafe production mutation escaped the fixture')

    def test_unknown_selector_has_pair_without_pb_or_helper_reads(self):
        trace = self.run_case("unknown")
        self.assertIn("selector=dead category=unclassified", trace)
        self.assertIn("result=-50 writeback=1", trace)
        self.assertNotIn("pb-unreadable", trace)

    def test_wrong_nonce_and_second_arm_refuse(self):
        self.run_case("invalid")


class ExtFSSaveTraceProtocolTest(unittest.TestCase):
    def test_actual_handler_reply_ack_and_malformed_recovery(self):
        import test_rpc_optional_arg as transport
        production = (ROOT / 'SheepShaver/src/Unix/rpc_server.cpp').read_text()
        handler = body(production, 'static int ns_rpc_handle_extfs_save_trace(')
        s = EXTFS.read_text()
        globals_ = s[s.index('#include "extfs_save_trace.h"'):s.index('#define DEBUG 0')]
        cpp = transport.TEST_CPP[:transport.TEST_CPP.index('int main() {')]
        start = cpp.index('static std::atomic<int> g_handler_calls')
        end = cpp.index('static void send_i32', start)
        cpp = cpp[:start] + handler + '\n' + cpp[end:]
        cpp = cpp.replace('namespace {', 'using int32=int32_t;using uint32=uint32_t;using uint64=uint64_t;\n' + globals_ + '\nnamespace {', 1)
        cpp += PROTOCOL_MAIN
        with tempfile.TemporaryDirectory(prefix='extfs-save-rpc-') as name:
            tmp = Path(name)
            (tmp / 'sysdeps.h').write_text(transport.SYSDEPS_H)
            (tmp / 'debug.h').write_text(transport.DEBUG_H)
            source = tmp / 'test.cpp'; source.write_text(cpp)
            exe = tmp / 'test'
            build = subprocess.run(['c++', '-std=c++17', '-pthread', '-I', str(tmp), '-I', str(ROOT / 'shared/Unix'), '-I', str(INC), str(source), '-o', str(exe)], text=True, capture_output=True, timeout=60)
            self.assertEqual(build.returncode, 0, build.stderr)
            for gate in ['0', '1']:
                result = subprocess.run([str(exe)], env=dict(os.environ, NS_EXTFS_SAVE_TRACE=gate), text=True, capture_output=True, timeout=10)
                self.assertEqual(result.returncode, 0, result.stderr)


PROTOCOL_MAIN = r"""
int main() {
    int sv[2]; assert(socketpair(AF_UNIX,SOCK_STREAM,0,sv)==0);
    rpc_connection_t *srv=(rpc_connection_t*)calloc(1,sizeof(rpc_connection_t));
    srv->type=RPC_CONNECTION_SERVER;srv->status=RPC_STATUS_IDLE;srv->socket=sv[0];srv->server_socket=-1;
    static const rpc_method_descriptor_t descs[]={{RPC_METHOD_EXTFS_SAVE_TRACE,ns_rpc_handle_extfs_save_trace}};
    assert(rpc_method_add_callbacks(srv,descs,1)==RPC_ERROR_NO_ERROR);
    std::vector<int> results;
    std::thread worker([&] {for(int i=0;i<11;++i)results.push_back(rpc_dispatch(srv));});
    int cli=sv[1];
    send_i32(cli,RPC_MESSAGE_START);send_i32(cli,RPC_METHOD_EXTFS_SAVE_TRACE);
    send_i32(cli,RPC_TYPE_INT32);send_i32(cli,1);send_i32(cli,RPC_MESSAGE_END);
    assert(recv_i32(cli)==RPC_MESSAGE_FAILURE);
    // A plausible arm with an extra argument MUST NOT consume the one shot.
    send_i32(cli,RPC_MESSAGE_START);send_i32(cli,RPC_METHOD_EXTFS_SAVE_TRACE);
    send_string_arg(cli,"arm:17:i");send_string_arg(cli,"extra");send_i32(cli,RPC_MESSAGE_END);
    assert(recv_i32(cli)==RPC_MESSAGE_FAILURE);
    auto request=[&](const char *text) {
        send_i32(cli,RPC_MESSAGE_START);send_i32(cli,RPC_METHOD_EXTFS_SAVE_TRACE);
        send_string_arg(cli,text);send_i32(cli,RPC_MESSAGE_END);return expect_ok_reply(cli);
    };
    bool on=strcmp(getenv("NS_EXTFS_SAVE_TRACE"),"1")==0;
    assert(request("arm:42949672960:i").find("invalid")!=std::string::npos);
    assert(request("arm:17:../bad").find(on?"invalid":"disabled")!=std::string::npos);
    assert(request("arm:17:i").find(on?"armed":"disabled")!=std::string::npos);
    assert(request("arm:18:i").find(on?"already-used":"disabled")!=std::string::npos);
    assert(request("status:18").find(on?"refused":"disabled")!=std::string::npos);
    assert(request("status:17").find(on?"armed":"disabled")!=std::string::npos);
    assert(request("stop:17").find(on?"stopped":"disabled")!=std::string::npos);
    assert(request("status:17").find(on?"stopped":"disabled")!=std::string::npos);
    assert(request("stop:17:unexpected").find("invalid")!=std::string::npos);
    worker.join();assert(results.size()==11);
    assert(results[0]==RPC_MESSAGE_FAILURE && results[1]==RPC_MESSAGE_FAILURE);
    for(size_t i=2;i<results.size();++i)assert(results[i]==RPC_METHOD_EXTFS_SAVE_TRACE);
    close(cli);rpc_exit(srv);return 0;
}
"""


if __name__ == "__main__":
    unittest.main()
