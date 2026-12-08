#!/usr/bin/env python3
"""Execute the actual ExtFS probe with deterministic File Manager trap edges.

Run with --source /absolute/path/to/rom_patches.cpp to select the candidate.
No emulator, guest assets, mounts, or real filesystem I/O occur in the C++ fixture.
The pre-repair function prints success in six injected error cases; mutations
retain that negative control without depending on an archived source file.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

arguments = argparse.ArgumentParser(add_help=False)
arguments.add_argument("--source", type=Path)
options, remaining = arguments.parse_known_args()
sys.argv = [sys.argv[0], *remaining]
promoted_root = Path(__file__).resolve().parents[1]
SOURCE = options.source or (
    promoted_root / "src/rom_patches.cpp" if (promoted_root / "src/rom_patches.cpp").exists()
    else Path.cwd() / "SheepShaver/src/rom_patches.cpp")
ROOT = Path.cwd() / "SheepShaver"
if (promoted_root / "src/include/macos_util.h").exists():
    ROOT = promoted_root


def function(source, name):
    start = source.index("static void " + name + "(")
    brace = source.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


PRELUDE = r'''
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>
using uint32=uint32_t; using uint16=uint16_t; using int16=int16_t;
struct M68kRegisters { uint32 a[8]={},d[8]={}; uint32 pc=0; };
enum { STR_EXTFS_VOLUME_NAME=1 };
static const char *GetString(int n) { assert(n==STR_EXTFS_VOLUME_NAME); return "Unix"; }
static std::vector<uint8_t> memory(65536,0);
static uint32 next_address=4096;
static uint32 alloc(unsigned n) {
    uint32 a=next_address; next_address+=(n+19)&~3u;
    assert(next_address<memory.size()); return a;
}
static uint16 ReadMacInt16(uint32 a) { return (memory.at(a)<<8)|memory.at(a+1); }
static uint32 ReadMacInt32(uint32 a) { return (uint32(ReadMacInt16(a))<<16)|ReadMacInt16(a+2); }
static void WriteMacInt8(uint32 a,unsigned v) { memory.at(a)=v; }
static void WriteMacInt16(uint32 a,unsigned v) { memory.at(a)=v>>8; memory.at(a+1)=v; }
static void WriteMacInt32(uint32 a,uint32 v) { WriteMacInt16(a,v>>16); WriteMacInt16(a+2,v); }
static void Mac2Host_memcpy(void *out,uint32 a,unsigned n) {
    assert(uint64_t(a)+n<=memory.size()); memcpy(out,memory.data()+a,n);
}
struct SheepVar {
    uint32 address;
    explicit SheepVar(unsigned n):address(alloc(n)) {}
    uint32 addr() const { return address; }
};
template<unsigned N> struct SheepArray: SheepVar { SheepArray():SheepVar(N) {} };
struct SheepString: SheepVar {
    explicit SheepString(const char *s):SheepVar(strlen(s)+1) {
        memcpy(memory.data()+address,s,strlen(s)+1);
    }
};
static std::string mode, written;
static const std::string seed="owned host seed\r";
static std::vector<std::string> operations;
static std::map<int,std::string> handles;
static unsigned close_failures=0;
static std::string pascal(uint32 a) {
    unsigned n=memory.at(a); assert(uint64_t(a)+n+1<=memory.size());
    return std::string((const char*)memory.data()+a+1,n);
}
'''

TRAPS = r'''
static void Execute68kTrap(uint16 trap,M68kRegisters *r) {
    uint32 pb=r->a[0]; assert(uint64_t(pb)+SIZEOF_IOParam<=memory.size());
    int16 error=noErr;
    if(trap==0xa008) {
        operations.push_back("create");
        assert(pascal(ReadMacInt32(pb+ioNamePtr))=="Unix:ns1010-extfs-fixture.txt");
    } else if(trap==0xa000) {
        std::string path=pascal(ReadMacInt32(pb+ioNamePtr));
        bool is_seed=path=="Unix:host-seed.txt";
        unsigned permission=memory.at(pb+ioPermssn);
        std::string kind=is_seed ? "seed" : permission==3 ? "main-write" : "main-read";
        operations.push_back("open-"+kind);
        assert(ReadMacInt32(pb+ioMisc)==0 && ReadMacInt16(pb+ioVRefNum)==0);
        assert(permission==(kind=="main-write" ? 3u:1u));
        if(is_seed && mode=="seed-absent") error=fnfErr;
        else if(is_seed && mode=="seed-open-other-error") error=-54;
        else {
            int ref=is_seed?43:kind=="main-write"?41:42;
            assert(!handles.count(ref)); handles[ref]=kind;
            WriteMacInt16(pb+ioRefNum,ref);
        }
    } else if(trap==0xa003 || trap==0xa002) {
        int ref=int16(ReadMacInt16(pb+ioRefNum)); assert(handles.count(ref));
        std::string kind=handles.at(ref);
        uint32 buffer=ReadMacInt32(pb+ioBuffer), count=ReadMacInt32(pb+ioReqCount);
        assert(ReadMacInt16(pb+ioPosMode)==1 && ReadMacInt32(pb+ioPosOffset)==0);
        assert(ReadMacInt32(pb+ioActCount)==0 && uint64_t(buffer)+count<=memory.size());
        if(trap==0xa003) {
            assert(kind=="main-write"); operations.push_back("write-main");
            written=std::string((const char*)memory.data()+buffer,count);
            WriteMacInt32(pb+ioActCount,count);
        } else {
            assert(kind=="main-read" || kind=="seed"); operations.push_back("read-"+kind);
            const std::string &bytes=kind=="seed"?seed:written;
            unsigned actual=std::min<unsigned>(count,bytes.size());
            if(kind=="seed" && mode=="seed-read-fail") { error=-36; actual=2; }
            else if(kind=="seed" && mode=="seed-empty") { error=-39; actual=0; }
            else if(kind=="seed" && mode!="healthy-noerr") error=-39;
            memcpy(memory.data()+buffer,bytes.data(),actual); WriteMacInt32(pb+ioActCount,actual);
        }
    } else if(trap==0xa001) {
        int ref=int16(ReadMacInt16(pb+ioRefNum)); assert(handles.count(ref));
        std::string kind=handles.at(ref); operations.push_back("close-"+kind);
        if((kind=="main-write" && mode=="write-close-fail") ||
           (kind=="main-read" && mode=="read-close-fail") ||
           (kind=="seed" && mode=="seed-close-fail")) { error=-36; ++close_failures; }
        handles.erase(ref); // A failed close was attempted; this asserts no claim about real cleanup.
    } else assert(!"unexpected File Manager trap");
    WriteMacInt16(pb+ioResult,uint16(error)); r->d[0]=uint16(error);
}
'''

DRIVER = r'''
int main(int argc,char **argv) {
    assert(argc==2); mode=argv[1]; ns_disk_classic_extfs_probe("fixture");
    printf("{\"operations\":[");
    for(unsigned i=0;i<operations.size();i++) printf("%s\"%s\"",i?",":"",operations[i].c_str());
    printf("],\"close_failures\":%u,\"open_handles\":%u,\"payload_hex\":\"",close_failures,unsigned(handles.size()));
    for(unsigned char c:written) printf("%02x",c);
    puts("\"}");
}
'''


class ExtfsProbeCloses(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp=tempfile.TemporaryDirectory(prefix="extfs-probe-closes-")
        cls.addClassCleanup(cls.temp.cleanup)
        cls.directory=Path(cls.temp.name)
        cls.compiler=shutil.which("clang++") or shutil.which("c++")
        if not cls.compiler:
            raise RuntimeError("C++ compiler required for actual-production-body fixture")
        cls.body=function(SOURCE.read_text(),"ns_disk_classic_extfs_probe")
        header=(ROOT/"src/include/macos_util.h").read_text(encoding="latin-1")
        start=header.index("enum {\t// IOParam struct")
        cls.layout=header[start:header.index("};",start)+2]
        errors=[]
        for name in ("noErr","dupFNErr","fnfErr"):
            match=re.search(r"\b"+name+r"\s*=\s*(-?\d+)",header)
            if not match:
                raise AssertionError("actual File Manager constant missing: "+name)
            errors.append(name+"="+match[1])
        cls.layout+="\nenum {"+",".join(errors)+"};\n"
        cls.binary=cls.compile(cls.body,"actual")
        print("SOURCE",SOURCE,"FUNCTION_SHA256",hashlib.sha256(cls.body.encode()).hexdigest())

    @classmethod
    def compile(cls, body, name):
        cpp=cls.directory/(name+".cpp"); binary=cls.directory/name
        cpp.write_text(PRELUDE+cls.layout+TRAPS+body+DRIVER)
        result=subprocess.run([cls.compiler,"-std=c++14","-Wall","-Wextra","-Werror",
            str(cpp),"-o",str(binary)],capture_output=True,text=True,timeout=30)
        if result.returncode:
            raise AssertionError(result.stderr)
        return binary

    def run_case(self, mode, binary=None):
        result=subprocess.run([str(binary or self.binary),mode],capture_output=True,text=True,timeout=5)
        self.assertEqual(result.returncode,0,result.stderr)
        evidence=json.loads(result.stdout)
        self.assertEqual(bytes.fromhex(evidence["payload_hex"]),b"ns1010 extfs probe fixture\r")
        self.assertEqual(evidence["open_handles"],0)
        self.assertEqual(evidence["close_failures"],int(mode.endswith("close-fail")))
        # Inspect actual execution alongside the production receipt, never receipt strings alone.
        self.assertEqual(evidence["operations"][:4],["create","open-main-write","write-main","close-main-write"])
        return result.stderr,evidence

    def assert_contract(self, mode, binary=None):
        output,evidence=self.run_case(mode,binary)
        main_pass=re.findall(r"^\[DISK-CLASSIC-EXTFS\] fixture: PASS .*",output,re.M)
        seed_pass=re.findall(r"^\[DISK-CLASSIC-EXTFS\] fixture-host-seed: PASS .*",output,re.M)
        success=mode in ("healthy","healthy-noerr","seed-absent")
        self.assertEqual(len(main_pass),int(success),output)
        if success:
            self.assertNotIn(": FAIL",output)
            self.assertIn("PASS wrote 27 bytes to 'Unix:ns1010-extfs-fixture.txt'",main_pass[0])
            receipt=dict(re.findall(r"(\w+)=(-?\d+)",main_pass[0]))
            for name,value in {"create":"0","open":"0","write":"0","close":"0",
                               "fileRef":"41","read":"0","read_bytes":"27","read_close":"0"}.items():
                self.assertEqual(receipt.get(name),value,main_pass[0])
            for name,value in receipt.items():
                if "close" in name:
                    self.assertEqual(value,"0",main_pass[0])
            self.assertEqual(evidence["close_failures"],0)
            self.assertEqual(len(seed_pass),int(mode!="seed-absent"),output)
            expected=["create","open-main-write","write-main","close-main-write",
                      "open-main-read","read-main-read","close-main-read","open-seed"]
            self.assertEqual(evidence["operations"],expected+([] if mode=="seed-absent" else ["read-seed","close-seed"]))
            if mode=="seed-absent":
                self.assertNotIn("fixture-host-seed:",output)
                self.assertNotIn("read-seed",evidence["operations"])
            else:
                self.assertIn("PASS read 16 bytes from 'Unix:host-seed.txt'",seed_pass[0])
                self.assertIn("payload='owned host seed",seed_pass[0])
                self.assertRegex(seed_pass[0],r" close=0 payload=",seed_pass[0])
                self.assertEqual(evidence["operations"][-3:],["open-seed","read-seed","close-seed"])
        else:
            self.assertIn(": FAIL",output)
            self.assertEqual(len(seed_pass),0,output)
            if mode=="write-close-fail":
                self.assertNotIn("open-main-read",evidence["operations"])
            elif mode=="read-close-fail":
                self.assertIn("close-main-read",evidence["operations"])
                self.assertNotIn("open-seed",evidence["operations"])
            elif mode=="seed-open-other-error":
                self.assertEqual(evidence["operations"][-1],"open-seed")
                self.assertNotIn("close-seed",evidence["operations"])
            else:
                self.assertEqual(evidence["operations"][-1],"close-seed")
        return output,evidence

    def test_healthy_eof_seed(self): self.assert_contract("healthy")
    def test_healthy_noerr_seed(self): self.assert_contract("healthy-noerr")
    def test_write_close_error_refuses(self): self.assert_contract("write-close-fail")
    def test_read_close_error_refuses(self): self.assert_contract("read-close-fail")
    def test_seed_close_error_refuses(self): self.assert_contract("seed-close-fail")
    def test_seed_read_error_refuses_main_pass(self): self.assert_contract("seed-read-fail")
    def test_empty_seed_refuses_main_pass(self): self.assert_contract("seed-empty")
    def test_absent_seed_is_optional(self): self.assert_contract("seed-absent")
    def test_other_seed_open_error_refuses(self): self.assert_contract("seed-open-other-error")

    def test_unsafe_mutations_are_rejected(self):
        # These mutate evaluated production data flow; the fake trap still returns the error.
        ignored_closes,count=re.subn(
            r"(const\s+int16\s+\w*close\w*\s*=\s*)\(int16\)ReadMacInt16\(pb\s*\+\s*ioResult\)",
            r"\g<1>noErr",self.body)
        self.assertGreaterEqual(count,3,"production must capture all three close results before meaningful mutation")
        mutant=self.compile(ignored_closes,"ignored-closes")
        for mode in ("write-close-fail","read-close-fail","seed-close-fail"):
            with self.subTest(mutation="ignored-closes",mode=mode):
                with self.assertRaises(AssertionError): self.assert_contract(mode,mutant)
        start=self.body.index('// If the host seeded')
        end=self.body.index('\n\tfprintf(stderr, "[DISK-CLASSIC-EXTFS] %s: PASS',start)
        seed_chunk=self.body[start:end]
        self.assertIn("return;",seed_chunk,"seed failures must propagate before mutation")
        body=self.body[:start]+seed_chunk.replace("return;","/* mutation: ignored seed failure */")+self.body[end:]
        mutant=self.compile(body,"ignored-seed-errors")
        for mode in ("seed-read-fail","seed-close-fail","seed-open-other-error"):
            with self.subTest(mutation="ignored-seed-errors",mode=mode):
                with self.assertRaises(AssertionError): self.assert_contract(mode,mutant)


if __name__=="__main__":
    unittest.main()
