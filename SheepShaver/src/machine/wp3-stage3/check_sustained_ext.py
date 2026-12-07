"""Compile the exact route block against a deliberately small host/ROM fixture."""
import os
from pathlib import Path
import subprocess
import tempfile

src = Path(__file__).resolve().parents[2]
glue = (src / "kpx_cpu/sheepshaver_glue.cpp").read_text()
start = glue.index('\tstatic const char *const mode = getenv("NS_WP4_EXT_TRIAL");')
end = glue.index('\n\tns_ext_origin_pc = te.srr0;', start)
source = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
using uint32 = uint32_t;
struct powerpc_registers {};
struct Transition { uint32 pc = 0x00f14880; uint32 msr = 0x1000; };
static constexpr uint32 NK_VECTOR_EXT_SLOT_OFFSET = 20;
static bool ns_s1_low_armed = true, ns_xlate_armed = true, ns_m18_vm_shadow_active_flag = false;
static bool ns_coherent_vmon_active = false;
static bool ns_dm_end_irq_active, exact = true, readable = true;
static bool corrupt_stub, corrupt_slot, sample, can_start, expected_physical;
static int depth = 1, samples, records;
static bool eligible_at_record, failed_at_record;
static bool TrampolineLoaderActiveRomIsExactV0228() { return exact; }
static int current_execute_depth() { return depth; }
static const powerpc_registers *regs_for_jit() { return nullptr; }
static bool wp4_ext_physical_readable(uint32, std::size_t) { return readable; }
static uint32 vm_phys_read_memory_4(uint32 pc)
{
	static const uint32 words[] = {
		0x48000008, 0x48000028, 0x7c3143a6, 0x7c2802a6, 0x7c3243a6,
		0x7c3342a6, 0x80210014, 0x7c2803a6, 0x4e800021, 0x00000500,
	};
	if (pc >= 0x500 && pc < 0x528)
		return words[(pc - 0x500) / 4] ^ (corrupt_stub && pc == 0x520);
	assert(pc == 0x1034);
	return corrupt_slot ? 0x00f14700 : 0x00f14880;
}
namespace wp4_ext_trial {
static bool can_start() { return ::can_start; }
static void begin(const powerpc_registers *, uint32 handler, bool physical, bool)
{
	assert(handler == 0x00f14880 && physical == expected_physical);
	++samples;
}
static bool record_sustained(bool eligible, bool physical, bool guard_failed)
{
	++records;
	eligible_at_record = eligible;
	failed_at_record = guard_failed;
	assert(physical == expected_physical);
	return sample && eligible;
}
static void refuse() {}
}
static bool choose(uint32 vec_base = 0x1020, Transition te = {})
{
''' + glue[start:end] + r'''
	return physical;
}
int main()
{
	const char *mode = getenv("NS_WP4_EXT_TRIAL");
	const bool sustained = strcmp(mode, "sustained") == 0;
	const bool sustained_control = strcmp(mode, "sustained-control") == 0;
	expected_physical = sustained;
	assert(choose() == sustained && samples == 0);
	if (sustained || sustained_control) {
		assert(records == 1 && eligible_at_record && !failed_at_record);
		sample = true;
		assert(choose() == sustained && samples == 1);
		expected_physical = false;
		for (bool *guard : {&corrupt_stub, &corrupt_slot}) {
			*guard = true;
			assert(!choose() && !eligible_at_record && failed_at_record && samples == 1);
			*guard = false;
		}
		readable = false;
		assert(!choose() && failed_at_record);
		readable = true;
		assert(!choose(0xfffffffc) && failed_at_record);
		assert(!choose(0x1020, {0x00f14880, 0x1030}) && failed_at_record);
		for (bool *gate : {&ns_s1_low_armed, &ns_xlate_armed, &exact}) {
			*gate = false;
			assert(!choose() && !eligible_at_record && !failed_at_record);
			*gate = true;
		}
		ns_m18_vm_shadow_active_flag = true;
		assert(!choose() && !eligible_at_record);
		ns_m18_vm_shadow_active_flag = false;
		ns_coherent_vmon_active = true;
		assert(!choose() && !eligible_at_record);
		ns_coherent_vmon_active = false;
		depth = 2;
		assert(!choose() && !eligible_at_record);
		depth = 1;
		ns_dm_end_irq_active = true;
		assert(!choose() && !eligible_at_record);
	} else {
		assert(records == 0);
		can_start = true;
		expected_physical = strcmp(mode, "1") == 0;
		assert(choose() == expected_physical);
		assert(samples == (expected_physical || strcmp(mode, "control") == 0));
		assert(records == 0);
	}
}
'''
with tempfile.TemporaryDirectory(prefix='wp4-route-') as tmp:
    binary = Path(tmp) / 'route'
    subprocess.run(['c++', '-std=c++17', '-x', 'c++', '-', '-o', str(binary)],
                   input=source, text=True, check=True, timeout=120)
    for mode in ('', '1', 'control', 'sustained', 'sustained-control'):
        subprocess.run([str(binary)], env=dict(os.environ, NS_WP4_EXT_TRIAL=mode), check=True, timeout=30)
        print(f'WP4 EXT route {mode or "off"}: PASS')

execute = (src / "kpx_cpu/src/cpu/ppc/ppc-execute.cpp").read_text()
start = execute.index("static Phase current_phase = Phase::boot;")
end = execute.index("\nbool can_start()", start)
lifecycle = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "wp4_ext_trial.h"
using uint32 = uint32_t;
static wp4_arena_poll::Mode fixture_arena_mode = wp4_arena_poll::off;
wp4_arena_poll::Mode wp4_arena_poll::mode() { return fixture_arena_mode; }
namespace wp4_ext_trial {
bool active;
static bool sustained_sample;
static unsigned deliveries;
''' + execute[start:end] + r'''
}
int main()
{
	using namespace wp4_ext_trial;
	// Finder can advance the phase before any external delivery. A warm
	// restart must restore boot attribution even in this zero-EXT case.
	phase(Phase::desktop);
	assert(current_phase == Phase::desktop && !sustained_seen);
	reset_lifecycle();
	assert(current_phase == Phase::boot && !sustained_seen);
	assert(record_sustained(true, true, false));
	assert(phase_counts.physical == 1 && phase_counts.sampled == 1);
	// #3117 arena-poll trial: off, a listed PC changes nothing; armed, a listed PC is
	// counted by route and sampled outside the ordinary cadence, an unlisted one is not.
	offer_ext_site(0x68067f40u);
	assert(arena_pending_site == -1);
	fixture_arena_mode = wp4_arena_poll::count;
	for (int i = 0; i < 20; ++i)
		(void)record_sustained(true, true, false);   // past the first-8 cadence
	offer_ext_site(0x68067f44u);
	assert(arena_pending_site == -1);
	offer_ext_site(0x68067f40u);
	assert(record_sustained(true, false, false));    // eligible, stock: sampled anyway
	assert(arena_run[wp4_arena_poll::site_index(0x68067f40u)].stock == 1);
	offer_ext_site(0x68067f40u);
	assert(!record_sustained(false, false, true));
	assert(arena_run[wp4_arena_poll::site_index(0x68067f40u)].guard_failed == 1);
	note_dec(0x68066080u);
	assert(arena_run[wp4_arena_poll::site_index(0x68066080u)].dec == 1);
	phase(Phase::exit);
}
'''
with tempfile.TemporaryDirectory(prefix='wp4-lifecycle-') as tmp:
    binary = Path(tmp) / 'lifecycle'
    subprocess.run(['c++', '-std=c++17', '-I', str(src / 'include'), '-x', 'c++',
                    '-', '-o', str(binary)], input=lifecycle, text=True, check=True, timeout=120)
    subprocess.run([str(binary)], check=True, timeout=30)
    print('WP4 EXT warm restart after zero-EXT boot + arena-poll counters: PASS')

# #3270 review: the arena-poll trial arms only on an exact v02.28 ROM with guest VM off and no
# VM shadow; before the ROM identity is bound it is pending (nothing armed, nothing latched).
scope = r'''
#include <cassert>
#include <cstdint>
#include <cstring>
#include "wp4_ext_trial.h"
int main()
{
	using namespace wp4_arena_poll;
	assert(scope_refusal(true, true, false, false) == nullptr);
	assert(scope_refusal(false, false, false, false) == scope_pending);
	assert(strcmp(scope_refusal(true, false, false, false), "rom-not-exact-v02.28") == 0);
	assert(strcmp(scope_refusal(true, true, true, false), "guest-vm-on-requested") == 0);
	assert(strcmp(scope_refusal(true, true, false, true), "vm-shadow-active") == 0);
	assert(strcmp(scope_refusal(false, false, true, false), "guest-vm-on-requested") == 0);
	assert(site_index(0x6806e1a0u) >= 0 && site_index(0x6806e1a4u) < 0 && site_count == 13);
}
'''
with tempfile.TemporaryDirectory(prefix='wp4-arena-scope-') as tmp:
    binary = Path(tmp) / 'scope'
    subprocess.run(['c++', '-std=c++17', '-I', str(src / 'include'), '-x', 'c++',
                    '-', '-o', str(binary)], input=scope, text=True, check=True, timeout=120)
    subprocess.run([str(binary)], check=True, timeout=30)
    print('WP4 arena-poll scope refusal (v02.28, VM off, no VM shadow; pending before ROM bind): PASS')

# Structural: mode() must consult scope_refusal with the live ROM identity and VM state, and
# must return off while pending, so an env-only arm cannot emit polls on another ROM.
mode_src = execute[execute.index('namespace wp4_arena_poll {'):execute.index('namespace wp4_ext_trial {\nbool active;')]
for needle in ('scope_refusal(TrampolineLoaderRomIdentityBound()',
               'TrampolineLoaderActiveRomIsExactV0228()',
               'ns_m18_vm_shadow_active_flag != 0',
               'if (why == scope_pending)\n\t\treturn off;',
               '[WP4-ARENA-POLL] REFUSED reason=%s'):
    assert needle in mode_src, needle
print('WP4 arena-poll mode() consults the scope at run time: PASS')
