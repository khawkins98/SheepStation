#include "ns_vm_cs_bracket.h"
#include <assert.h>
#include <stdio.h>
#include <string>

static uint32_t g_base = 0x002c9ff0u;
static int rd(uint32_t a, uint32_t *v)
{
    if (a == ns_vm_cs_bracket::BASECELL_A) *v = g_base + ns_vm_cs_bracket::BASEDELTA_A;
    else if (a == ns_vm_cs_bracket::BASECELL_B) *v = g_base + ns_vm_cs_bracket::BASEDELTA_B;
    else return 0;
    return 1;
}
static int rd_bad(uint32_t a, uint32_t *v)
{
    if (!rd(a, v)) return 0;
    if (a == ns_vm_cs_bracket::BASECELL_B) ++*v;
    return 1;
}
static std::string report(ns_vm_cs_bracket::Bracket &b)
{
    FILE *f = tmpfile(); assert(f); b.report(f); fflush(f); rewind(f);
    std::string s; char buf[512]; while (fgets(buf, sizeof buf, f)) s += buf;
    fclose(f); return s;
}
static void hit(ns_vm_cs_bracket::Bracket &b, uint32_t pc, uint32_t a7)
{
    b.observe(pc + 2u, a7); b.observe(pc + 2u, a7); /* duplicate hook is deduped */
}
int main()
{
    ns_vm_cs_bracket::Bracket b; assert(b.derive(rd));
    hit(b, g_base + ns_vm_cs_bracket::STUB_FIRST + 26 * 6, 0x1000);
    hit(b, 0x5000ec58, 0x0ff8); hit(b, 0x5000ee58, 0x0fd8);
    hit(b, 0x5000ee8e, 0x0fd8); hit(b, 0x00085ee0, 0x0fd8);
    hit(b, 0x5000ee90, 0x0fd8);
    hit(b, g_base + 0x4f96, 0x0fd8); hit(b, g_base + 0x3aea, 0x0fd8);
    hit(b, 0x5000ee8e, 0x0fd8); hit(b, 0x00085ee0, 0x0fd8);
    hit(b, 0x5000ee90, 0x0fd8);
    hit(b, g_base + 0x4f96, 0x0fd8); hit(b, g_base + 0x3b4a, 0x0fd8);
    hit(b, g_base + ns_vm_cs_bracket::STUB_FIRST + 26 * 6, 0x1000);
    hit(b, 0x5000ec58, 0x0ff8); hit(b, g_base + 0x4f96, 0x0fd8);
    hit(b, g_base + 0x3aea, 0x0fd8);
    std::string s = report(b);
    assert(s.find("selector-common=3 acquire=2 release=1") != std::string::npos);
    assert(s.find("LAST-MATCHED gen=1") != std::string::npos);
    assert(s.find("FIRST-UNMATCHED-PINNED-OR-RETAINED gen=2") != std::string::npos);
    assert(s.find("pred_vec=26") != std::string::npos);
    assert(s.find("pre_l2=1") != std::string::npos);
    assert(b.generation(1)->post.drain_call);
    assert(b.generation(1)->post.fe01);
    assert(b.generation(1)->post.drain_return);

    ns_vm_cs_bracket::Bracket bad;
    assert(!bad.derive(rd_bad));
    assert(report(bad).find("NON-MEASUREMENT") != std::string::npos);

    ns_vm_cs_bracket::Bracket invalid; assert(invalid.derive(rd));
    hit(invalid, g_base + 0x4f96, 1); hit(invalid, g_base + 0x4fa4, 1);
    std::string si = report(invalid);
    assert(si.find("acquire=0 release=0") != std::string::npos);

    ns_vm_cs_bracket::Bracket nested; assert(nested.derive(rd));
    hit(nested, g_base + 0x4f96, 100); hit(nested, g_base + 0x3aea, 100);
    hit(nested, 0x5000ee8e, 100);
    hit(nested, g_base + ns_vm_cs_bracket::STUB_FIRST + 22 * 6, 92);
    hit(nested, g_base + 0x4f96, 92); hit(nested, g_base + 0x3aea, 92);
    hit(nested, g_base + 0x3b4a, 92); hit(nested, 0x5000eec8, 92);
    assert(nested.generation(2)->post.rte);
    assert(!nested.generation(1)->post.rte);
    hit(nested, g_base + 0x4f96, 100);
    hit(nested, 0x5000ee90, 100);
    hit(nested, g_base + 0x3b4a, 100);
    hit(nested, 0x5000eec8, 100);
    std::string sn = report(nested);
    assert(sn.find("depth=0 underflow=0") != std::string::npos);
    assert(sn.find("FIRST-UNMATCHED-PINNED-OR-RETAINED NONE") != std::string::npos);
    assert(sn.find("LAST-MATCHED gen=1") != std::string::npos);
    assert(nested.generation(1)->post.drain_return);
    assert(!nested.generation(2)->post.drain_return);
    assert(nested.generation(1)->post.rte && nested.generation(2)->post.rte);

    ns_vm_cs_bracket::Bracket nostubsel; assert(nostubsel.derive(rd));
    hit(nostubsel, g_base + 0x4f96, 100); hit(nostubsel, g_base + 0x3aea, 100);
    hit(nostubsel, g_base + ns_vm_cs_bracket::STUB_FIRST + 22 * 6, 92);
    hit(nostubsel, 0x5000ee90, 100); hit(nostubsel, g_base + 0x3b4a, 100);
    assert(nostubsel.generation(1)->post.drain_return);

    ns_vm_cs_bracket::Bracket phase; assert(phase.derive(rd));
    hit(phase, g_base + ns_vm_cs_bracket::STUB_FIRST + 23 * 6, 100);
    hit(phase, 0x5000eec8, 100); hit(phase, g_base + 0x4f96, 100);
    hit(phase, g_base + 0x3aea, 100); hit(phase, 0x5000ee8e, 100);
    hit(phase, 0x00085ee0, 100);
    assert(phase.generation(1)->pred.rte);
    assert(!phase.generation(1)->post.rte);
    assert(!phase.generation(1)->post.drain_return);

    ns_vm_cs_bracket::Bracket under; assert(under.derive(rd));
    hit(under, g_base + 0x4f96, 1); hit(under, g_base + 0x3b4a, 1);
    assert(report(under).find("underflow=1") != std::string::npos);

    ns_vm_cs_bracket::Bracket over; assert(over.derive(rd));
    hit(over, g_base + 0x2ebe, 100); hit(over, g_base + 0x3aea, 100);
    for (int i = 0; i < 70; ++i) {
        hit(over, g_base + 0x4faa, 90); hit(over, g_base + 0x3aea, 90);
        hit(over, g_base + 0x3b4a, 90); hit(over, g_base + 0x4f96, 90);
    }
    std::string so = report(over);
    assert(so.find("overwritten=7") != std::string::npos);
    assert(so.find("release_for_unretained_open=0") != std::string::npos);
    assert(so.find("depth=1 underflow=0") != std::string::npos);
    assert(so.find("FIRST-UNMATCHED-PINNED-OR-RETAINED gen=1 source=worker") != std::string::npos);
    assert(over.generation(1) && !over.generation(1)->released);
    assert(over.generation(71) && over.generation(71)->released);

    ns_vm_cs_bracket::Bracket dead; assert(dead.derive(rd));
    assert(report(dead).find("dispatch lane or acquire-body liveness missing") != std::string::npos);

    ns_vm_cs_bracket::Bracket worker_only; assert(worker_only.derive(rd));
    hit(worker_only, g_base + 0x2ebe, 100);
    hit(worker_only, g_base + 0x3aea, 100);
    std::string sw = report(worker_only);
    assert(sw.find("selector-common=0 acquire=1 release=0") != std::string::npos);
    assert(sw.find("CALLBACK-LANE NON-MEASUREMENT") != std::string::npos);
    assert(sw.find("FIRST-UNMATCHED-PINNED-OR-RETAINED gen=1 source=worker") != std::string::npos);
    assert(sw.find("dispatch lane or acquire-body liveness missing") == std::string::npos);
    puts("test_ns_vm_cs_bracket: PASS (46 checks)");
}
