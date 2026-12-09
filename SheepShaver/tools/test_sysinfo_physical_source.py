"""Execute production publication/idle/reset bodies with split memory domains.

No guest assets. Physical NK storage and logical host-accessor storage are
independent; the latter can refuse, or serve a valid but unrelated prefix.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src/kpx_cpu/sheepshaver_glue.cpp"


def function(source, name):
    start = source.index(name + "(")
    start = source.rfind("\n", 0, start) + 1
    brace = source.index("{", start)
    depth, end = 1, brace + 1
    while depth:
        depth += (source[end] == "{") - (source[end] == "}")
        end += 1
    return source[start:end]


PRELUDE = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <stdexcept>
#include <string>
#include "ns_sysinfo_prefix.h"
#include "ns_irp_redirect.h"
#include "nk_kdp.h"
using uint32 = uint32_t;
static uint32 RAMBase=0, RAMSize=0x08000000, KernelDataAddr=0x68ffe000;
static uint32 sdr1=0x07f0000f, version=0x02280009;
static uint32 source=0x07ef4dc0, destination=0x5fffedc0;
static unsigned reads=0, writes=0, logical_source_reads=0;
static unsigned producer_reads=0;
static bool wrong_frame=false, change_source_on_write=false;
static bool live_kdp_enabled=true;
bool MachineFrontierGate(const char*) { return live_kdp_enabled; }
static std::map<uint32,uint32> physical, logical;
alignas(4) static uint32 arena[4]={0,0,0,0x12345678};
static uintptr_t ns_m18_natmem_emu_base=(uintptr_t)arena-destination;
static uint32 pml_live_get_sdr1() { return sdr1; }
static uint32 TrampolineRomVirt() { return 0x50000000; }
static bool TrampolineLoaderRan() { return true; }
static uint32 vm_phys_read_memory_4(uint32 a) {
    ++reads; if(a>=source && a<source+12) ++producer_reads;
    return physical.at(a);
}
static uint32 ReadMacInt32(uint32 a) {
    if(a==0x50310004) return version;
    if(a>=source && a<source+12) {
        ++logical_source_reads;
        if(!wrong_frame) throw std::runtime_error("logical-nonresident");
        return logical.at(a);
    }
    return logical.at(a);
}
static void WriteMacInt32(uint32 a,uint32 v) {
    ++writes; logical[a]=v;
    if(change_source_on_write) physical[source]=0;
}
static const void* Mac2HostAddr(uint32) { throw std::runtime_error("raw-pointer-reread"); }
static bool ns_m18_sysinfo_published=true, ns_m18_sysinfo_idle_confirmed=false;
static uint32 ns_m18_sysinfo_live_addr=source, ns_m18_sysinfo_public_addr=destination;
static bool ns_m18_legacy_inforecord_aliased=false, ns_m18_memsize_legacy_rebased=false;
static uint32 ns_m18_memsize_legacy_logical_top=0, ns_m18_memsize_legacy_physical_top=0;
static uint32 ns_m18_memsize_legacy_logical_size=0, ns_m18_memsize_legacy_physical_size=0;
static uint32 g_ns_trampoline_processor_info=0,g_ns_trampoline_hwinfo=0;
static bool g_ns_processor_info_published=false,g_ns_legacy_inforecord_not_applicable=false;
static bool g_ns_processor_info_not_applicable=false;
static int ns_wp3_trap_latch_state() { return 0; }
static int ns_wp3_rfi_latch_state() { return 0; }
static void ns_wp3_trap_latch_reset_boot(int) {}
static void ns_wp3_rfi_latch_reset_boot(int) {}
'''

MAIN = r'''
static void setup() {
    uint32 kdp=ns_nk_live_kdp_base(sdr1);
    physical[kdp-0x20]=kdp-0xa000;
    physical[source]=RAMSize-0x4000;
    physical[source+4]=RAMSize-0x4ad000;
    physical[source+8]=RAMSize-0x4ad000;
    // A plausible but unrelated resident logical prefix must not be published.
    logical[source]=0x04000000;
    logical[source+4]=logical[source+8]=0x03f00000;
}
int main(int argc,char**argv) {
    assert(argc==2); std::string mode=argv[1];
    if(mode=="wrongframe256") {
        RAMSize=0x10000000; sdr1=0x0fe0000f; source=0x0fdf4dc0;
        ns_m18_sysinfo_live_addr=source; wrong_frame=true;
    }
    if(mode=="forge") live_kdp_enabled=false;
    setup();
    if(mode=="restartfresh") {
        ns_m18_guest_memory_accounting_reset();
        sdr1=0x07e0000f; source=0x07df4dc0;
        setup();
        ns_m18_sysinfo_published=true;
        ns_m18_sysinfo_live_addr=source;
        ns_m18_sysinfo_public_addr=destination;
    }
    if(mode=="v0213" || mode=="v0213wrongversion" || mode=="v0213badspan") {
        uint32 kdp=ns_nk_live_kdp_base(sdr1);
        source=kdp+0xce0; ns_m18_sysinfo_live_addr=source;
        physical[kdp-0x20]=0;
        physical[source]=RAMSize-0x4000;
        physical[source+4]=physical[source+8]=RAMSize-0x4ad000;
        version=mode=="v0213wrongversion" ? 0x02280009 : 0x02130009;
    }
    uint32 expected_physical=physical[source], expected_usable=physical[source+4];
    if(mode=="corrupt") physical[source+4]=RAMSize+0x1000;
    if(mode=="foreign") ns_m18_sysinfo_live_addr=source+0x10;
    if(mode=="outofrange") { sdr1=0x09000000; }
    if(mode=="zerosdr1") sdr1=0;
    if(mode=="v0213badspan") ns_m18_sysinfo_live_addr=RAMSize-8;
    if(mode=="straddlesram") ns_m18_sysinfo_live_addr=RAMSize-8;
    if(mode=="misalignedirp") physical[ns_nk_live_kdp_base(sdr1)-0x20]++;
    if(mode=="changedgeneration") {
        uint32 previous=source; sdr1=0x07e0000f;
        physical[ns_nk_live_kdp_base(sdr1)-0x20]=0x07df4000;
        source=previous;
    }
    if(mode=="restart") ns_m18_guest_memory_accounting_reset();
    if(mode=="captured") change_source_on_write=true;
    try { ns_m18_sysinfo_idle_confirm(); }
    catch(const std::exception &e) { fprintf(stderr,"unexpected accessor: %s\n",e.what()); return 2; }
    bool good=mode=="nonresident128" || mode=="wrongframe256" || mode=="captured" || mode=="v0213" || mode=="restartfresh";
    assert(logical_source_reads==0);
    if(good) {
        assert(ns_m18_sysinfo_idle_confirmed && writes==3);
        assert(logical.at(destination)==expected_physical);
        assert(logical.at(destination+4)==expected_usable);
        assert(logical.at(destination+8)==expected_usable);
        auto seen=NsReadSystemInfoArenaPrefix(arena);
        assert(seen.physical==expected_physical && seen.usable==expected_usable && seen.logical==expected_usable);
        assert(arena[3]==0x12345678);
        unsigned before=reads; ns_m18_sysinfo_idle_confirm(); assert(reads==before && writes==3);
    } else {
        assert(!ns_m18_sysinfo_idle_confirmed && writes==0);
        if(mode!="corrupt") assert(producer_reads==0);
        if(mode=="zerosdr1" || mode=="forge") assert(reads==0);
        assert(arena[0]==0 && arena[1]==0 && arena[2]==0 && arena[3]==0x12345678);
        if(mode=="restart") assert(reads==0 && !ns_m18_sysinfo_published && !ns_m18_sysinfo_live_addr && !ns_m18_sysinfo_public_addr);
    }
}
'''


class PhysicalSourceTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix="sysinfo-physical-")
        cls.addClassCleanup(cls.temp.cleanup)
        source = SOURCE.read_text()
        profile = (ROOT / "src/machine/machine_profile.cpp").read_text()
        start = source.index("struct NsSystemInfoPublication {")
        end = source.index("\n#endif", start)
        cls.body = (function(profile, "NewWorldSystemInfoPrefixValidFor") + "\n" +
                    source[start:end] + "\n" + function(source, "ns_m18_sysinfo_idle_confirm") +
                    "\n" + function(source, "ns_m18_guest_memory_accounting_reset"))
        cls.binary = cls.compile(cls.body, "candidate")

    @classmethod
    def compile(cls, body, name):
        path = Path(cls.temp.name) / (name + ".cpp")
        path.write_text(PRELUDE + body + MAIN)
        binary = path.with_suffix("")
        subprocess.run([os.environ.get("CXX", "c++"), "-std=c++14", "-D__APPLE__",
                        "-I", str(ROOT / "src/include"), str(path), "-o", str(binary)],
                       check=True, capture_output=True, timeout=30)
        return binary

    def run_case(self, mode, binary=None):
        return subprocess.run([str(binary or self.binary), mode], capture_output=True, timeout=5)

    def test_domains_and_refusals(self):
        for mode in ("nonresident128", "wrongframe256", "captured", "corrupt", "foreign",
                     "outofrange", "straddlesram", "misalignedirp", "changedgeneration", "restart",
                     "restartfresh", "v0213", "v0213wrongversion", "zerosdr1", "forge", "v0213badspan"):
            with self.subTest(mode=mode):
                result = self.run_case(mode)
                self.assertEqual(result.returncode, 0, result.stderr.decode())

    def test_unsafe_mutations_are_rejected(self):
        mutations = {
            "logical-read": ("vm_phys_read_memory_4(source)", "ReadMacInt32(source)", "nonresident128"),
            "wrong-frame": ("vm_phys_read_memory_4(source)", "ReadMacInt32(source)", "wrongframe256"),
            "foreign-read": ("if (!ns_m18_sysinfo_physical_source(source))", "if (false)", "foreign"),
            "corrupt-prefix": ("if (!NewWorldSystemInfoPrefixValidFor(RAMSize, live.physical, live.usable, live.logical))",
                "if (false)", "corrupt"),
            "fresh-capture": ("NsRepairSystemInfoArenaPrefix(arena, live)",
                "NsRepairSystemInfoArenaPrefix(arena, NsSystemInfoPrefix{vm_phys_read_memory_4(source), live.usable, live.logical})", "captured"),
        }
        for name, (old, new, mode) in mutations.items():
            with self.subTest(mutation=name):
                self.assertIn(old, self.body)
                binary = self.compile(self.body.replace(old, new), name)
                self.assertNotEqual(self.run_case(mode, binary).returncode, 0)


if __name__ == "__main__":
    unittest.main()
