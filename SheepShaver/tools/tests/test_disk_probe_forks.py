"""Actual GuestProbe fork/delete producer + dispatch/reset fixture; no guest/image."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / 'SheepShaver/src/rom_patches.cpp'


def function(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    while ';' in source[start:opening]:  # skip an actual forward declaration
        start = source.index(signature, start + len(signature))
        opening = source.index('{', start)
    end, depth = opening + 1, 1
    while depth:
        depth += (source[end] == '{') - (source[end] == '}')
        end += 1
    return source[start:end]


def fixture():
    source = SOURCE.read_text()
    enums = '\n'.join(re.findall(r'enum\s*\{.*?\};', (ROOT/'SheepShaver/src/include/macos_util.h').read_text(encoding='latin1'), re.S))
    volume = source[source.index('enum {\n\tns_vol_fBsyErr'):source.index('enum NsVolumeRequestKind')]
    globals_ = source[source.index('enum { ns_probe_ioFDirIndex'):source.index('static void ns_probe_pstr')]
    signatures = ['static void ns_probe_pstr(', 'static void ns_probe_zero_pb(',
        'static bool ns_probe_name_ok(', 'static bool ns_probe_root_name(', 'static bool ns_probe_epoch(',
        'static bool ns_probe_completed(', 'static bool ns_probe_slots_current(', 'static void ns_probe_list(', 'static void ns_probe_stat(',
        'static void ns_probe_write(', 'static void ns_probe_file_op(',
        'static void ns_probe_hold_fork(', 'static void ns_probe_hold(',
        'static void ns_probe_release_fork(', 'static void ns_probe_release(',
        'static void ns_probe_publish(', 'void ns_disk_volume_probe_tick(', 'void ns_disk_volume_mount_reset(']
    pending = re.search(r'static const int16 ns_probe_pending_result = \d+;',source).group(0)
    resolver = function(source, 'static int16 ns_vol_vrefnum_for_drive(')
    return PRELUDE + enums + volume + GLOBALS + globals_ + pending + TRAPS + resolver + '\n' + '\n'.join(function(source, name) for name in signatures) + MAIN

PRELUDE = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <string>
#include <vector>
using uint8=uint8_t;using uint16=uint16_t;using uint32=uint32_t;using uint64=uint64_t;using int16=int16_t;
#define FOURCC(a,b,c,d) ((uint32(a)<<24)|(uint32(b)<<16)|(uint32(c)<<8)|uint32(d))
struct M68kRegisters {uint32 a[8]={},d[8]={};};
static std::vector<uint8> memory(1024*1024);
static uint32 next_address=4096;
static bool poison=false;
static uint32 alloc(unsigned n) {auto a=next_address;next_address+=(n+19)&~3u;assert(next_address<memory.size());return a;}
static uint8 ReadMacInt8(uint32 a) {assert(!poison);return memory.at(a);}
static uint16 ReadMacInt16(uint32 a) {return (ReadMacInt8(a)<<8)|ReadMacInt8(a+1);}
static uint32 ReadMacInt32(uint32 a) {return (uint32(ReadMacInt16(a))<<16)|ReadMacInt16(a+2);}
static void WriteMacInt8(uint32 a,uint8 n) {assert(!poison);memory.at(a)=n;}
static void WriteMacInt16(uint32 a,uint16 n) {WriteMacInt8(a,n>>8);WriteMacInt8(a+1,n);}
static void WriteMacInt32(uint32 a,uint32 n) {WriteMacInt16(a,n>>16);WriteMacInt16(a+2,n);}
struct SheepVar {uint32 a;explicit SheepVar(unsigned n):a(alloc(n)){} uint32 addr()const{return a;}};
template<unsigned N>struct SheepArray:SheepVar{SheepArray():SheepVar(N){}};
struct SheepString:SheepVar {explicit SheepString(const char *s):SheepVar(strlen(s)+1) {memcpy(memory.data()+a,s,strlen(s)+1);}};
static std::string pascal(uint32 a) {unsigned n=ReadMacInt8(a);std::string s;for(unsigned i=0;i<n;++i)s+=char(ReadMacInt8(a+1+i));return s;}
"""
GLOBALS = r"""
static uint32 ns_vol_boot_generation=1;
static uint32 ns_vol_eject_generation=0;
static int ns_vol_mount_slot=-1,ns_vol_pending_mount=0;
static bool ns_vol_servicing=false;
enum{NS_VOL_TIMEOUT=1};
struct {int outcome;const char *loss_boundary;}ns_vol_mount_result;
static void ns_vol_complete(int,decltype(ns_vol_mount_result)) {assert(false);}
static uint64 ns_vol_now_ns() {static uint64 n=0;return n+=100000000;}
static void DiskDumpVolumeQueues(const char*) {assert(false);}
void ns_disk_volume_probe_tick();
void ns_disk_volume_mount_reset();
"""
TRAPS = r"""
struct Open {int vref;std::string name;bool rf;};
static std::map<int,Open> refs;
static std::map<std::string,bool> files;
static std::map<std::string,unsigned> sizes;
static std::vector<uint16> traps;
static int next_ref=42, create_error=0, open_error=0, close_error=0;
static uint16 reset_on=0,unreturned_on=0;
static bool reenter=false;
static const char *volname(int drive) {return drive==1?"Unix":drive==2?"Overnight Work":"Boot";}
static std::string key(int vref,const std::string &name) {return std::to_string(vref)+":"+name;}
static void Execute68kTrap(uint16 trap,M68kRegisters *r) {
    traps.push_back(trap);const uint32 pb=r->a[0];
    if(unreturned_on==trap) {
        unreturned_on=0;r->d[0]=0; // same epoch; side effect may already have happened
        if(trap==0xa001) {int ref=int16(ReadMacInt16(pb+ioRefNum));refs.erase(ref);refs[ref]={-2,"reused",false};}
        else if(trap==0xa209) {int vref=int16(ReadMacInt16(pb+ioVRefNum));files[key(vref,pascal(ReadMacInt32(pb+ioNamePtr)))]=false;}
        return; // ioResult deliberately unchanged
    }
    if(reset_on==trap) {
        reset_on=0;ns_disk_volume_mount_reset();refs.clear();refs[42]={-2,"reused",false};
        assert(ns_probe_servicing); // reset must not release the active command guard
        auto n=traps.size();ns_disk_volume_probe_tick();assert(traps.size()==n);
        poison=true;return;
    }
    if(reenter) {reenter=false;auto n=traps.size();ns_disk_volume_probe_tick();assert(traps.size()==n);}
    int16 error=0;
    if(trap==0xa207) {
        auto index=ReadMacInt16(pb+ns_vol_ioVolIndex);assert(index>=1&&index<=32);
        if(index>3) error=-35;
        else {
            int drive=index==1?8:index==2?1:2;auto name=std::string(volname(drive));
            auto ptr=ReadMacInt32(pb+ioNamePtr);WriteMacInt8(ptr,name.size());
            for(unsigned i=0;i<name.size();++i)WriteMacInt8(ptr+1+i,name[i]);
            WriteMacInt16(pb+ns_vol_ioVDrvInfo,drive);WriteMacInt16(pb+ioVRefNum,drive==8?-54:drive==1?-2:-3);
        }
    } else if(trap==0xa001) {
        int ref=int16(ReadMacInt16(pb+ioRefNum));assert(refs.count(ref));
        error=close_error;if(!error)refs.erase(ref);
    } else if(trap==0xa003) {
        int ref=int16(ReadMacInt16(pb+ioRefNum));assert(refs.count(ref));
        auto count=ReadMacInt32(pb+ioReqCount);sizes[key(refs[ref].vref,refs[ref].name)]=count;
        WriteMacInt32(pb+ioActCount,count);
    } else if(trap==0xa20c) {
        int vref=int16(ReadMacInt16(pb+ioVRefNum));assert(vref==-2||vref==-3);
        assert(ReadMacInt32(pb+ns_probe_ioDirID)==2);
        auto index=ReadMacInt16(pb+ns_probe_ioFDirIndex);std::string name;
        if(index==0)name=pascal(ReadMacInt32(pb+ioNamePtr));
        else if(index==1) {
            for(auto item:files)if(item.second&&item.first.rfind(std::to_string(vref)+":",0)==0) {name=item.first.substr(item.first.find(':')+1);break;}
        }
        if(name.empty()||!files[key(vref,name)])error=-43;
        else {
            auto ptr=ReadMacInt32(pb+ioNamePtr);WriteMacInt8(ptr,name.size());for(unsigned i=0;i<name.size();++i)WriteMacInt8(ptr+1+i,name[i]);
            WriteMacInt32(pb+ns_probe_ioFlLgLen,sizes[key(vref,name)]);
        }
    } else {
        int vref=int16(ReadMacInt16(pb+ioVRefNum));assert(vref==-2||vref==-3);
        std::string name=pascal(ReadMacInt32(pb+ioNamePtr));assert(name.size()<=31);
        auto colon=name.find(':');if(colon!=std::string::npos)name=name.substr(colon+1);
        auto path=key(vref,name);
        if(trap==0xa208||trap==0xa008) {
            if(trap==0xa208)assert(ReadMacInt32(pb+ns_probe_ioDirID)==2);
            error=create_error?create_error:files[path]?-48:0;if(!error)files[path]=true;
        } else if(trap==0xa209) {
            assert(ReadMacInt32(pb+ns_probe_ioDirID)==2);
            error=files[path]?0:-43;
            for(auto item:refs)if(item.second.vref==vref&&item.second.name==name)error=-47;
            if(!error)files[path]=false;
        } else if(trap==0xa200||trap==0xa20a||trap==0xa000) {
            if(trap!=0xa000)assert(ReadMacInt32(pb+ns_probe_ioDirID)==2);
            assert(ReadMacInt8(pb+ioPermssn)==3);
            error=open_error?open_error:files[path]?0:-43;
            if(!error) {assert(refs.size()<2);int ref=next_ref++;refs[ref]={vref,name,trap==0xa20a};WriteMacInt16(pb+ioRefNum,ref);}
        } else assert(false);
    }
    r->d[0]=0x1234ffff; // no producer may substitute D0 for the actual PB status
    WriteMacInt16(pb+ioResult,error);
}
"""
MAIN = r"""
static long seq=0;
static std::string directory;
static std::string command(const std::string &text, bool newline=true) {
    ++seq;{std::ofstream f(directory+"/cmd",std::ios::binary);f<<seq<<" "<<text;if(newline)f<<"\n";}
    ns_disk_volume_probe_tick();std::ifstream f(directory+"/ack");std::string ack;std::getline(f,ack);
    auto verb=text.substr(0,text.find(' '));auto prefix=std::to_string(seq)+" "+verb+" ";
    assert(ack.find(prefix)==0);printf("ACK %s\n",ack.c_str());return ack.substr(prefix.size());
}
static void contains(const std::string &reply,const std::string &part) {assert(reply.find(part)!=std::string::npos);}
int main(int argc,char **argv) {
    assert(argc==3);directory=argv[1];std::string mode=argv[2];
    if(mode=="off") {
        {std::ofstream f(directory+"/cmd");f<<"1 delete 1 q\n";}
        ns_disk_volume_probe_tick();assert(traps.empty()&&ns_probe_last_seq==-1);
        std::ifstream ack(directory+"/ack");assert(!ack.good());return 0;
    }
    if(mode=="matrix") {
        for(int drive:{1,2}) {
            std::string d=std::to_string(drive);
            contains(command("create "+d+" q"),"create_err=0");contains(command("delete "+d+" q"),"delete_err=0");
            contains(command("create "+d+" q"),"create_err=0");contains(command("holdfork "+d+" q df"),"open_err=0");
            contains(command("delete "+d+" q"),"delete_err=-47");
            auto count=traps.size();contains(command("holdfork "+d+" q df"),"CANNOT-MEASURE");assert(traps.size()==count);
            contains(command("holdfork "+d+" q rf"),"open_err=0");contains(command("delete "+d+" q"),"delete_err=-47");
            count=traps.size();contains(command("hold "+d+" q"),"CANNOT-MEASURE");assert(traps.size()==count);
            contains(command("write "+d+" q abc"),"CANNOT-MEASURE held-ref-capacity");assert(traps.size()==count);
            contains(command("releasefork df"),"close_err=0");contains(command("delete "+d+" q"),"delete_err=-47");
            contains(command("releasefork rf"),"close_err=0");contains(command("delete "+d+" q"),"delete_err=0");
            contains(command("create "+d+" q"),"create_err=0");contains(command("holdfork "+d+" q rf"),"open_err=0");
            contains(command("delete "+d+" q"),"delete_err=-47");contains(command("releasefork rf"),"close_err=0");contains(command("delete "+d+" q"),"delete_err=0");
            contains(command("create "+d+" other"),"create_err=0");contains(command("holdfork "+d+" other df"),"open_err=0");
            contains(command("create "+d+" q"),"create_err=0");contains(command("delete "+d+" q"),"delete_err=0");contains(command("releasefork df"),"close_err=0");
        }
    } else if(mode=="legacy-extra") {
        contains(command("write 1 q abc"),"create_err=0 open_err=0 write_err=0 close_err=0 wrote=3 expected=3 volume='Unix'");
        contains(command("stat 1 q"),"err=0 lglen=3 volume='Unix'");
        contains(command("list 1"),"count=1 names=q");
    } else if(mode=="legacy") {
        contains(command("hold 1 q"),"create_err=0 open_err=0 fileref=42 volume='Unix'");
        contains(command("holdfork 1 q rf"),"open_err=0");
        contains(command("release"),"close_err=0 fileref=42");contains(command("releasefork rf"),"close_err=0");
        assert(refs.empty());
    } else if(mode=="bounds") {
        for(auto text:{"create 0 q","delete 32768 q","delete 1 q extra","releasefork df extra","holdfork 1 q both","create 1 xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"}) {
            auto n=traps.size();contains(command(text),"CANNOT-MEASURE");assert(traps.size()==n);
        }
        contains(command("create 1 Alien:q"),"CANNOT-MEASURE root-name-volume-mismatch");
        contains(command("create 1 Unix:q"),"create_err=0");contains(command("holdfork 1 Unix:q df"),"open_err=0");
        auto count=refs.size();contains(command("holdfork 2 q rf"),"CANNOT-MEASURE held-forks-target-differs");assert(refs.size()==count);
    } else if(mode=="failures") {
        create_error=-36;contains(command("create 1 q"),"create_err=-36");create_error=0;
        contains(command("create 1 q"),"create_err=0");open_error=-54;contains(command("holdfork 1 q rf"),"open_err=-54 fileref=NA");assert(refs.empty());open_error=0;
        next_ref=1234;contains(command("holdfork 1 q df"),"fileref=1234");
        close_error=-36;contains(command("releasefork df"),"close_err=-36 fileref=1234");
        auto n=traps.size();contains(command("releasefork df"),"CANNOT-MEASURE prior-close-failed");assert(traps.size()==n);
    } else if(mode=="default-resolver") {
        ns_vol_boot_generation=0;char name[32];assert(ns_vol_vrefnum_for_drive(2,name,sizeof(name))==-3);assert(!strcmp(name,"Overnight Work"));
    } else if(mode=="zero-open") {
        contains(command("create 1 q"),"create_err=0");next_ref=0;
        contains(command("holdfork 1 q df"),"CANNOT-MEASURE nonpositive-success-refnum open_err=0 fileref=0");
        auto n=traps.size();contains(command("releasefork df"),"CANNOT-MEASURE uncertain-probe-ref");assert(traps.size()==n);
    } else if(mode=="partial") {
        contains(command("create 1 q"),"create_err=0");contains(command("holdfork 1 q df"),"fileref=42");open_error=-54;
        contains(command("holdfork 1 q rf"),"open_err=-54 fileref=NA");assert(refs.size()==1&&ns_probe_held[0].ref==42&&!ns_probe_held[1].ref);
        open_error=0;contains(command("releasefork df"),"close_err=0 fileref=42");
    } else if(mode=="duplicate") {
        contains(command("create 1 q"),"create_err=0");contains(command("holdfork 1 q df"),"fileref=42");next_ref=42;
        contains(command("holdfork 1 q rf"),"CANNOT-MEASURE duplicate-success-refnum open_err=0 fileref=42");
        auto n=traps.size();contains(command("releasefork df"),"CANNOT-MEASURE uncertain-probe-ref");assert(traps.size()==n);
    } else if(mode=="negative-open"||mode=="negative-write") {
        files[key(-2,"q")]=true;next_ref=-1234;auto n=traps.size();
        contains(command(mode=="negative-open"?"holdfork 1 q df":"write 1 q abc"),"CANNOT-MEASURE nonpositive-success-refnum open_err=0 fileref=-1234");
        for(auto i=n;i<traps.size();++i)assert(traps[i]!=0xa003&&traps[i]!=0xa001);
        assert(ns_probe_uncertain_ref&&!ns_probe_held[0].ref&&!ns_probe_held[1].ref);
    } else if(mode=="frame-bounds") {
        for(auto text:{std::string("delete 1 q\0hidden",17),std::string("delete 1 q\n2 delete 1 other"),std::string("delete 1 q ")+std::string(800,'x')}) {
            auto n=traps.size();contains(command(text),"CANNOT-MEASURE invalid-command-line");assert(traps.size()==n);
        }
        auto n=traps.size();contains(command("delete 1 q",false),"CANNOT-MEASURE invalid-command-line");assert(traps.size()==n);
    } else if(mode.rfind("pending-",0)==0) {
        files[key(-2,"q")]=true;std::string verb;
        if(mode=="pending-create") {unreturned_on=0xa208;verb="create 1 z";}
        else if(mode=="pending-delete") {unreturned_on=0xa209;verb="delete 1 q";}
        else if(mode=="pending-df") {unreturned_on=0xa200;verb="holdfork 1 q df";}
        else if(mode=="pending-rf") {unreturned_on=0xa20a;verb="holdfork 1 q rf";}
        else if(mode=="pending-close") {contains(command("hold 1 q"),"open_err=0");unreturned_on=0xa001;verb="releasefork df";}
        else if(mode=="pending-write") {unreturned_on=0xa003;verb="write 1 q abc";}
        else if(mode=="pending-meta") {unreturned_on=0xa207;verb="create 1 z";}
        else if(mode=="pending-stat") {unreturned_on=0xa20c;verb="stat 1 q";}
        else if(mode=="pending-list") {unreturned_on=0xa20c;verb="list 1";}
        else if(mode=="pending-legacy-create") {unreturned_on=0xa008;verb="hold 1 z";}
        else if(mode=="pending-legacy-open") {unreturned_on=0xa000;verb="write 1 q abc";}
        else assert(false);
        contains(command(verb),"CANNOT-MEASURE");
        if(mode!="pending-meta"&&mode!="pending-stat"&&mode!="pending-list")assert(ns_probe_uncertain_ref);
        if(mode=="pending-close") {
            auto n=traps.size();contains(command("releasefork df"),"CANNOT-MEASURE uncertain-probe-ref");
            assert(traps.size()==n&&ns_probe_held[0].ref==42);
            ns_disk_volume_mount_reset();assert(!ns_probe_uncertain_ref&&!ns_probe_held[0].ref);
            contains(command("create 1 fresh"),"create_err=0");assert(refs.count(42)); // do not close new unrelated owner
        }
    } else if(mode=="write-duplicate") {
        contains(command("hold 1 other"),"fileref=42");contains(command("create 1 q"),"create_err=0");
        next_ref=42;auto before=traps.size();
        contains(command("write 1 q abc"),"CANNOT-MEASURE duplicate-success-refnum create_err=-48 open_err=0 fileref=42");
        for(auto i=before;i<traps.size();++i)assert(traps[i]!=0xa003&&traps[i]!=0xa001);
        assert(ns_probe_held[0].ref==42&&ns_probe_uncertain_ref);
        auto n=traps.size();contains(command("releasefork df"),"CANNOT-MEASURE uncertain-probe-ref");assert(traps.size()==n);
    } else if(mode=="write-close-fail") {
        close_error=-36;contains(command("write 1 q abc"),"close_err=-36");auto n=traps.size();
        contains(command("create 1 x"),"CANNOT-MEASURE uncertain-probe-ref");assert(traps.size()==n);
    } else if(mode=="epoch0") {
        ns_vol_boot_generation=0;contains(command("create 1 q"),"CANNOT-MEASURE generation-changed");assert(traps.empty());
    } else if(mode=="reset-held") {
        contains(command("hold 1 q"),"open_err=0");auto n=traps.size();ns_disk_volume_mount_reset();
        refs.clear();refs[42]={-2,"reused",false};ns_disk_volume_probe_tick();assert(traps.size()==n); // pre-reset cmd must not replay
        contains(command("releasefork df"),"CANNOT-MEASURE no-held-file");assert(refs.count(42)&&traps.size()==n);
    } else if(mode=="stale") {
        contains(command("hold 1 q"),"open_err=0");++ns_vol_boot_generation;auto n=traps.size();
        contains(command("releasefork df"),"CANNOT-MEASURE stale-held-refs-discarded");assert(traps.size()==n&&ns_probe_held[0].ref==0);
    } else if(mode=="reenter") {
        reenter=true;contains(command("create 1 q"),"create_err=0");assert(!ns_probe_servicing);
        auto n=traps.size();ns_disk_volume_probe_tick();assert(traps.size()==n); // no replay
    } else if(mode=="reset-list"||mode=="reset-stat"||mode.rfind("reset-write-",0)==0) {
        files[key(-2,"q")]=true;
        reset_on=mode=="reset-list"||mode=="reset-stat"?0xa20c:uint16(strtoul(mode.substr(12).c_str(),nullptr,16));
        auto reply=command(mode=="reset-list"?"list 1":mode=="reset-stat"?"stat 1 q":"write 1 q abc");
        contains(reply,"CANNOT-MEASURE generation-changed");assert(poison&&!ns_probe_servicing);
        if(mode=="reset-write-a003")assert(traps.back()==0xa003); // no stale local-ref Close
    } else if(mode.rfind("reset-",0)==0) {
        uint16 trap=uint16(strtoul(mode.substr(6).c_str(),nullptr,16));
        if(trap==0xa001)contains(command("hold 1 q"),"open_err=0");
        else files[key(-2,"q")]=true;
        reset_on=trap;
        auto reply=command(trap==0xa001?"releasefork df":trap==0xa008||trap==0xa000?"hold 1 q":trap==0xa208?"create 1 z":trap==0xa209?"delete 1 q":trap==0xa20a?"holdfork 1 q rf":"holdfork 1 q df");
        contains(reply,"CANNOT-MEASURE generation-changed");assert(poison&&ns_probe_held[0].ref==0&&ns_probe_held[1].ref==0&&!ns_probe_servicing);
    } else assert(false);
    printf("PASS %s\n",mode.c_str());return 0;
}
"""


class DiskProbeForks(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory(prefix='disk-probe-forks-')
        cls.root = Path(cls.tmp.name)
        cls.source = cls.root/'fixture.cpp'
        cls.source.write_text(fixture())
        cls.binary = cls.root/'fixture'
        build = subprocess.run(['c++','-std=c++17','-Wall','-Wextra',str(cls.source),'-o',str(cls.binary)],capture_output=True,text=True,timeout=60)
        if build.returncode:
            raise AssertionError(build.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    def run_case(self, mode, enabled=True):
        with tempfile.TemporaryDirectory(dir=self.root) as d:
            env=dict(os.environ)
            if enabled:
                env['NS_M18_DISK_VOLUME_PROBE_DIR']=d
            else:
                env.pop('NS_M18_DISK_VOLUME_PROBE_DIR',None)
            run=subprocess.run([str(self.binary),d,mode],env=env,capture_output=True,text=True,timeout=10)
            self.assertEqual(run.returncode,0,run.stderr)
            echoes=[line.removeprefix('[DISK-PROBE] ') for line in run.stderr.splitlines() if re.match(r'^\[DISK-PROBE\] \d+ ',line)]
            acknowledgements=[line.removeprefix('ACK ') for line in run.stdout.splitlines() if line.startswith('ACK ')]
            self.assertEqual(echoes,acknowledgements,'in-band seq/verb/body differs from actual published ACK')
            for line in run.stderr.splitlines():
                if line.startswith('[DISK-PROBE] ') and line[13:14].isdigit():
                    self.assertRegex(line,r'^\[DISK-PROBE\] \d+ \w+ .+$')
            return run.stderr

    def test_explicit_gate_off(self):
        self.assertEqual(self.run_case('off',False),'')

    def test_real_producer_oracle_matrix_two_volume_bindings(self):
        self.run_case('matrix')

    def test_legacy_df_compatibility_and_two_total_slots(self):
        self.run_case('legacy')

    def test_legacy_write_list_stat_normal_reply_parity(self):
        self.run_case('legacy-extra')

    def test_legacy_write_list_stat_reset_refusal(self):
        for mode in ['reset-list','reset-stat',*[f'reset-write-{trap}' for trap in ['a207','a008','a000','a003','a001']]]:
            with self.subTest(mode=mode):
                self.run_case(mode)

    def test_name_argument_slot_and_volume_bounds(self):
        self.run_case('bounds')

    def test_actual_signed_failures_and_no_retry_after_failed_close(self):
        self.run_case('failures')

    def test_transient_write_cannot_write_or_close_a_retained_hold_ref(self):
        self.run_case('write-duplicate')

    def test_successful_file_refs_must_be_positive(self):
        self.run_case('negative-open')
        self.run_case('negative-write')

    def test_complete_single_line_required_before_any_guest_trap(self):
        self.run_case('frame-bounds')

    def test_pending_sentinel_never_becomes_zero_or_releases_ownership(self):
        for verb in ['create','delete','df','rf','close','write','meta','stat','list','legacy-create','legacy-open']:
            with self.subTest(verb=verb):
                self.run_case('pending-'+verb)

    def test_uncertain_write_close_blocks_new_mutation_until_reset(self):
        self.run_case('write-close-fail')

    def test_duplicate_success_refnum_refuses_without_closing_either_number(self):
        self.run_case('duplicate')

    def test_old_product_resolver_default_remains_unchanged(self):
        self.run_case('default-resolver')

    def test_zero_ref_and_partial_second_fork_failure(self):
        self.run_case('zero-open')
        self.run_case('partial')

    def test_generation_zero_cannot_disable_resolver_guard(self):
        self.run_case('epoch0')

    def test_reset_discards_refs_without_closing_reused_number(self):
        self.run_case('reset-held')

    def test_mismatched_epoch_discards_without_close(self):
        self.run_case('stale')

    def test_nested_idle_and_command_replay_refused(self):
        self.run_case('reenter')

    def test_resets_after_every_guest_trap_precede_pb_access(self):
        for trap in ['a207','a208','a209','a200','a20a','a001','a008','a000']:
            with self.subTest(trap=trap):
                self.run_case('reset-'+trap)

    def test_removed_epoch_and_reset_safety_guards_are_rejected(self):
        original=fixture()
        needle='if (expected_generation && expected_generation != ns_vol_boot_generation)'
        self.assertIn(needle,original)
        open_guard=('Execute68kTrap(legacy ? 0xa000 : fork ? 0xa20a : 0xa200, &r);\n'
                    '    if (!ns_probe_epoch(generation, out, size)) return;')
        self.assertIn(open_guard,original)
        write_guard=('Execute68kTrap(0xa003, &r); // PBWrite()\n'
                     '    if (!ns_probe_epoch(generation, out, out_size)) return;')
        self.assertIn(write_guard,original)
        pending_guard=('WriteMacInt16(pb + ioResult, (uint16)ns_probe_pending_result);\n'
                       '    Execute68kTrap(create ? 0xa208 : 0xa209, &r);')
        self.assertIn(pending_guard,original)
        variants=[(original.replace(needle,'if (false)',1),'reset-a207'),
                  (original.replace(open_guard,open_guard.split('\n')[0],1),'reset-a200'),
                  (original.replace(write_guard,write_guard.split('\n')[0],1),'reset-write-a003'),
                  (original.replace(pending_guard,pending_guard.split('\n')[1],1),'pending-delete'),
                  (original.replace('if (file_ref == ns_probe_held[0].ref || file_ref == ns_probe_held[1].ref)', 'if (false)',1),'write-duplicate'),
                  (original.replace('if (ref <= 0)', 'if (!ref)',1),'negative-open')]
        for index,(text,mode) in enumerate(variants):
            source=self.root/f'mutant-{index}.cpp';source.write_text(text)
            binary=self.root/f'mutant-{index}'
            build=subprocess.run(['c++','-std=c++17',str(source),'-o',str(binary)],capture_output=True,text=True,timeout=60)
            self.assertEqual(build.returncode,0,build.stderr)
            with tempfile.TemporaryDirectory(dir=self.root) as d:
                run=subprocess.run([str(binary),d,mode],env=dict(os.environ,NS_M18_DISK_VOLUME_PROBE_DIR=d),capture_output=True,text=True,timeout=10)
                self.assertNotEqual(run.returncode,0,'unsafe producer mutation escaped fixture')


if __name__=='__main__':
    unittest.main()
