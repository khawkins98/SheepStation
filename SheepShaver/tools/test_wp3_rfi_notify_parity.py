"""Synthetic host test of the production RFI seal and MSR notify predicate.

The other RFI hooks and real guest execution are outside this fixture.
"""
from pathlib import Path
import os
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp'


def function(source, signature):
    start = source.index(signature)
    opening = source.index('{', start)
    depth = 1
    pos = opening + 1
    while depth:
        if source[pos] == '{':
            depth += 1
        elif source[pos] == '}':
            depth -= 1
        pos += 1
    return source[start:pos]


class NotifyParity(unittest.TestCase):
    def test_changing_route_refuses_and_stable_paged_route_seals(self):
        source = SOURCE.read_text()
        seal = function(source, 'static void ns_wp3_rfi_latch_try_seal_live(')
        setter = function(source, 'void powerpc_cpu::set_msr_architectural(')
        start = setter.index('if (PagedMmuEnabled() ||')
        end = setter.index('\n\t\tpml_live_notify_msr(value);', start)
        notify_if = setter[start:end]
        prelude = r'''
#include "ns_wp3_rfi_latch.h"
#include <cassert>
using uint32 = uint32_t;
#define EXC_RFI_MSR_MASK NS_WP3_RFI_MSR_MASK
static bool paged, native_route, dsi, isi, xlate;
static bool PagedMmuEnabled() { return paged; }
static bool ns_core99_native_engine_active() { return native_route; }
namespace newsheep { namespace nkdr { namespace internal {
static bool guest_dsi_live_route_enabled() { return dsi; }
static bool guest_isi_live_route_requested() { return isi; }
}}}
static bool &ns_xlate_requested = xlate;
static bool g_paged_mmu_active;
static bool ns_edp_stage6_armed = false;
static uint32 ns_edp_redirect_live_edp;
static uint32 ns_xlate_hle_scope, ns_fl_hle_scope;
static uint32 KernelDataAddr = 0x68000000u;
static uint8_t live[4096], forge[4096];
static bool pml_live_data_translation_on() { return false; }
static const char *ns_wp3_rfi_latch_interlock_reason(bool, bool) { return nullptr; }
static uint32 ns_nk_live_kdp_base(uint32) { return 0x0fdfe000u; }
static bool pml_live_real_mode_page_identity(uint32, uint32_t *g) { *g = 7; return true; }
static uint8_t *vm_do_get_real_address_width(uint32 a, int) {
    return a == 0x0fdff000u ? live : forge;
}
static bool MachineProfileIsNewWorld() { return true; }
static bool MachineEnvFlag(const char *) { return true; }
static bool ns_m18_swi_mailbox_is_enabled() { return true; }
'''
        postlude = r'''
static bool slow_notifies() {
    NOTIFY_IF return true;
    return false;
}
int main() {
    const uint32 sdr1=0x0fe00000u, pc=0x00f24524u, end=0x00f24528u;
    NsWp3RfiLatchState &s=ns_wp3_rfi_latch_state();
    bool *dynamic[] = { &native_route, &dsi, &isi, &xlate };
    for (bool *route : dynamic) {
        paged=false; *route=true;
        assert(slow_notifies());
        ns_wp3_rfi_latch_try_seal_live(sdr1, 0, pc, end, false, false);
        assert(s.latched_sdr1 == 0 && s.seal_count == 0);
        *route=false;
        assert(!slow_notifies());
    }
    paged=true;
    ns_wp3_rfi_latch_try_seal_live(sdr1, 0, pc, end, false, false);
    assert(s.latched_sdr1 == sdr1 && s.seal_count == 1 && s.notify_pml_msr);
    for (bool *route : dynamic) {
        *route=true; assert(slow_notifies() == s.notify_pml_msr);
        *route=false; assert(slow_notifies() == s.notify_pml_msr);
    }
    assert(ns_wp3_rfi_latch_fast_eligible(s, sdr1, 0, end, 7));

    // #3398: Stage 6 one-page seal waits for live_edp activation and keeps notify parity
    ns_wp3_rfi_latch_invalidate(s);
    ns_edp_stage6_armed = true;
    ns_edp_redirect_live_edp = 0;
    ns_wp3_rfi_latch_try_seal_live(sdr1, 0, pc, end, false, false);
    assert(s.latched_sdr1 == 0);
    ns_edp_redirect_live_edp = 0x0fdff000u;
    paged = false;
    ns_wp3_rfi_latch_try_seal_live(sdr1, 0, pc, end, false, false);
    assert(s.latched_sdr1 == 0);
    paged = true;
    ns_wp3_rfi_latch_try_seal_live(sdr1, 0, pc, end, false, false);
    assert(s.latched_sdr1 == sdr1 && s.sealed_edp_live == 0x0fdff000u);
    assert(!s.ipl_mirror_enabled && !s.swi_mailbox_enabled && s.notify_pml_msr);
}
'''.replace('NOTIFY_IF', notify_if)
        with tempfile.TemporaryDirectory(prefix='wp3-notify-parity-') as tmp:
            cpp = Path(tmp) / 'fixture.cpp'
            exe = Path(tmp) / 'fixture'
            cpp.write_text(prelude + '\n' + seal + '\n' + postlude)
            subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-Wall', '-Wextra',
                            '-I', str(ROOT / 'src/include'), str(cpp), '-o', str(exe)], check=True, timeout=120)
            subprocess.run([str(exe)], check=True, timeout=30)
            # Reintroduce the former any-current-route guard: this must fail
            # on the first true-to-false route instead of passing vacuously.
            old_guard = '''if (!(PagedMmuEnabled() || ns_core99_native_engine_active() ||
                newsheep::nkdr::internal::guest_dsi_live_route_enabled() ||
                newsheep::nkdr::internal::guest_isi_live_route_requested() ||
                ns_xlate_requested))'''
            assert seal.count('if (!PagedMmuEnabled())') == 1
            mutant = seal.replace('if (!PagedMmuEnabled())', old_guard)
            cpp.write_text(prelude + '\n' + mutant + '\n' + postlude)
            subprocess.run([os.environ.get('CXX', 'c++'), '-std=c++17', '-Wall', '-Wextra',
                            '-I', str(ROOT / 'src/include'), str(cpp), '-o', str(exe)], check=True, timeout=120)
            failed = subprocess.run([str(exe)], capture_output=True, timeout=30)
            self.assertNotEqual(failed.returncode, 0, 'old OR guard escaped the behavior fixture')


if __name__ == '__main__':
    unittest.main()
