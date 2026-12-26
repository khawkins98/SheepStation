#!/usr/bin/env python3
"""Actual-source regressions for the 2026-12 fork-audit hardening fixes.

Each case extracts the shipped function (or table row) from its source file,
compiles it against small host-side test doubles, and runs it. Mutant controls
show each assertion can fail. No emulator, guest, SDL window or ROM runs.

What each case pins:
- wheel: SDL3 fractional wheel deltas accumulate into whole guest steps
  (20 x 0.1 -> 2 steps), reverse direction drops the leftover, one event
  sends at most one step (never more than the old one-step-per-event
  code), saturating before the int conversion; NaN/inf deltas are ignored;
  the wheel event uses the helper.
  Credit carbjo, PocketShaver 761d66fcb1.
- sdl init: init_sdl() detects failure under both SDL3 (bool) and SDL2 (int)
  return conventions; `== -1` is gone. Credit asvitkine 052ed9c02f.
- sdl renderer: "auto" is not passed to SDL as a driver name and a failed
  custom renderer retries the default once (source-level only; no window).
- rotl/rotr: every shift count 0..31 matches a reference rotate under UBSan
  (the old `x >> (32 - y)` is undefined at y == 0). Credit Photosounder
  3d20150d57.
- prefs: PrefsRemoveItem on the head node keeps the rest of the list.
  Credit asvitkine 052ed9c02f.
- mp3: both ExtFS type tables map .mp3 to 'MPEG'/'TVOD'. Credit Mihai
  Parparita 8a0941a1c7.
- open_rsrc (macOS ExtFS): the APFS O_CREAT retry passes a mode and tests the
  access mode via O_ACCMODE. Credit asvitkine, cebix 32b0e8757a.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[4]


def read(rel):
    return (ROOT / rel).read_text()


def function(text, signature):
    """Return one function definition by brace matching (no braces in its comments)."""
    start = text.index(signature)
    i = text.index('{', start) + 1
    depth = 1
    while depth:
        depth += (text[i] == '{') - (text[i] == '}')
        i += 1
    return text[start:i] + '\n'


class HostHardeningTest(unittest.TestCase):
    def build(self, td, name, text, extra=()):
        src, exe = Path(td) / (name + '.cpp'), Path(td) / name
        src.write_text(text)
        built = subprocess.run(['clang++', '-std=c++17', '-Wall', *extra, str(src), '-o', str(exe)],
                               capture_output=True, text=True, timeout=120)
        self.assertEqual(built.returncode, 0, built.stderr)
        return exe

    def run_exe(self, exe, args=()):
        return subprocess.run([str(exe), *args], capture_output=True, text=True, timeout=30)

    def check(self, name, prefix, code, main, mutants, extra=(), args=()):
        """Run the actual code (must pass) and each mutant (must fail)."""
        with tempfile.TemporaryDirectory() as td:
            run = self.run_exe(self.build(td, name, prefix + code + main, extra), args)
            self.assertEqual(run.returncode, 0, f'actual {name} failed:\n{run.stdout}{run.stderr}')
            for label, body in mutants.items():
                self.assertNotEqual(body, code, label)
                exe = self.build(td, name + '-mutant', prefix + body + main, extra)
                self.assertNotEqual(self.run_exe(exe, args).returncode, 0, label)

    # -- SDL3 wheel accumulation ------------------------------------------
    def test_wheel_deltas_accumulate_into_whole_steps(self):
        src = read('SheepShaver/src/SDL/video_sdl3.cpp')
        cap = re.search(r'enum \{ NS_WHEEL_MAX_STEPS_PER_EVENT = \d+ \};\n', src)
        self.assertIsNotNone(cap, 'wheel step cap missing')
        code = cap.group(0) + function(src, 'static int ns_wheel_accumulate_steps(')
        case = src[src.index('case SDL_EVENT_MOUSE_WHEEL: {'):]
        case = case[:case.index('break;')]
        self.assertIn('ns_wheel_accumulate_steps(ns_wheel_accum_y, event.wheel.y)', case)
        self.assertEqual(src.count('deliver_mouse_wheel(event.wheel.y < 0)'), 0, 'one step per event')
        prefix = '#include <cassert>\n#include <cmath>\n#include <cstdio>\n#include <limits>\n'
        main = r'''
static int feed(double &a, float d, int n){int t=0;for(int i=0;i<n;i++)t+=ns_wheel_accumulate_steps(a,d);return t;}
int main(){
 double a=0;assert(feed(a,0.1f,20)==2);              // trackpad: 20 small deltas, 2 steps
 a=0;assert(feed(a,-0.1f,20)==-2);
 a=0;assert(feed(a,0.9f,1)==0);assert(feed(a,0.1f,1)==1); // 0.9f+0.1f is 0.99999998: still a step
 a=0;assert(feed(a,1.0f,4)==4);                      // notched mouse: one step per notch
 a=0;assert(feed(a,3.5f,2)==2);assert(a==0);         // fast spin: still one step per event
 a=0;assert(feed(a,0.6f,1)==0);assert(feed(a,-0.6f,1)==0);assert(a<0); // reversal drops leftover
 a=0;assert(ns_wheel_accumulate_steps(a,100.0f)==NS_WHEEL_MAX_STEPS_PER_EVENT); // capped
 assert(ns_wheel_accumulate_steps(a,0.0f)==0);        // excess is dropped, not queued
 a=0;assert(ns_wheel_accumulate_steps(a,-100.0f)==-NS_WHEEL_MAX_STEPS_PER_EVENT);
 a=0;assert(ns_wheel_accumulate_steps(a,3.0e38f)==NS_WHEEL_MAX_STEPS_PER_EVENT); // beyond int range
 assert(ns_wheel_accumulate_steps(a,-3.0e38f)==-NS_WHEEL_MAX_STEPS_PER_EVENT);
 a=0;assert(ns_wheel_accumulate_steps(a,std::numeric_limits<float>::quiet_NaN())==0);
 assert(ns_wheel_accumulate_steps(a,std::numeric_limits<float>::infinity())==0);
 assert(std::isfinite(a)&&feed(a,0.5f,2)==1);         // still scrolls after a bad delta
 puts("wheel: fractional deltas accumulate, reverse resets, burst capped, bad deltas ignored");
}
'''
        self.check('wheel', prefix, code, main, {
            'no accumulation (old one-step-per-event)': code.replace('accum += delta;', 'accum = delta > 0 ? 1 : -1;'),
            'reversal keeps leftover': code.replace('\t\taccum = 0;\n', '\t\t;\n', 1),
            'no cap': code.replace('{ accum = 0; return NS_WHEEL_MAX_STEPS_PER_EVENT; }', ';'),
            'non-finite delta accepted': code.replace('if (!std::isfinite(delta))\n\t\treturn 0;', ''),
            'no epsilon': code.replace('const double eps = 1e-3;', 'const double eps = 0;'),
        })

    # -- SDL_Init polarity --------------------------------------------------
    def test_sdl_init_failure_detected_for_sdl3_and_sdl2(self):
        src = read('SheepShaver/src/Unix/main_unix.cpp')
        body = function(src, 'static bool init_sdl()')
        self.assertEqual(body.count('SDL_Init(sdl_flags) == -1'), 0, 'SDL3 bool compared with -1')
        m = re.search(r'#if SDL_VERSION_ATLEAST\(3, 0, 0\)\n\tconst bool sdl_init_ok = .*?#endif\n', body, re.S)
        self.assertIsNotNone(m, 'init_sdl must compute sdl_init_ok per SDL major version')
        snippet = m.group(0)
        self.assertIn('if (!sdl_init_ok) {', body[m.end():m.end() + 40])
        prefix = r'''
#include <cassert>
#include <cstdio>
#ifndef MAJOR
#error MAJOR
#endif
#define SDL_VERSION_ATLEAST(a,b,c) (MAJOR >= (a))
#if MAJOR >= 3
static bool init_result;static bool SDL_Init(int){return init_result;}
static void set(bool ok){init_result=ok;}
#else
static int init_result;static int SDL_Init(int){return init_result;}
static void set(bool ok){init_result=ok?0:-1;}
#endif
static bool probe(bool ok){set(ok);int sdl_flags=0;
'''
        main = r'''
	return sdl_init_ok;}
int main(){assert(probe(true));assert(!probe(false));puts("sdl init polarity ok");}
'''
        for major in ('3', '2'):
            with self.subTest(sdl=major):
                self.check('sdlinit' + major, prefix, snippet, main, {
                    'old == -1 test': snippet.replace('SDL_Init(sdl_flags);', 'SDL_Init(sdl_flags) != -1;')
                                      if major == '3' else
                                      snippet.replace('SDL_Init(sdl_flags) == 0;', '(bool)SDL_Init(sdl_flags);'),
                }, extra=('-DMAJOR=' + major, '-Wno-unused-function'))

    def test_sdl_renderer_auto_and_fallback_source(self):
        src = read('SheepShaver/src/SDL/video_sdl3.cpp')
        self.assertEqual(src.count('SDL_strcasecmp(render_driver_str.c_str(), "auto") != 0'), 1,
                         '"auto" passed to SDL verbatim')
        i = src.index('sdl_renderer = SDL_CreateRenderer(sdl_window, NULL);')
        tail = src[i:i + 1200]
        self.assertIn('if (!sdl_renderer && custom_render_driver &&', tail)
        self.assertIn('SDL_strcasecmp(render_driver_str.c_str(), default_render_driver) != 0', tail)
        self.assertIn('SDL_SetHint(SDL_HINT_RENDER_DRIVER, default_render_driver);', tail)
        self.assertEqual(tail.count('SDL_CreateRenderer(sdl_window, NULL)'), 2, 'retry exactly once')

    # -- rotl/rotr ----------------------------------------------------------
    def test_rotates_defined_for_every_shift_count(self):
        src = read('SheepShaver/src/kpx_cpu/src/cpu/ppc/ppc-operations.hpp')
        rot = ''.join(re.findall(r'^DEFINE_OP2\(rot[lr], .*\n', src, re.M))
        self.assertEqual(rot.count('DEFINE_OP2'), 2, rot)
        prefix = r'''
#include <cassert>
#include <cstdint>
#include <cstdio>
typedef uint32_t uint32;
#define DEFINE_OP2(NAME, TYPE, EXPR) struct op_##NAME { static inline TYPE apply(TYPE x, TYPE y) { return EXPR; } };
'''
        main = r'''
int main(int argc,char**){
 volatile uint32 xs[]={0x80000001u,0x12345678u,0xffffffffu,0u,1u};
 for(uint32 x: xs) for(volatile uint32 y=0;y<32;y++){
  uint64_t d=(uint64_t)x<<32|x;
  uint32 l=(uint32)(d>>(32-y)), r=(uint32)(d>>y);
  assert(op_rotl::apply(x,y)==l);assert(op_rotr::apply(x,y)==r);
 }
 puts("rotl/rotr match reference for 0..31 under UBSan");return argc>1;
}
'''
        ubsan = ('-fsanitize=undefined', '-fno-sanitize-recover=all', '-O0')
        self.check('rotate', prefix, rot, main, {
            'old unmasked rotl': rot.replace('(x >> ((0U - y) & 31))', '(x >> (32 - y))'),
            'old unmasked rotr': rot.replace('(x << ((0U - y) & 31))', '(x << (32 - y))'),
        }, extra=ubsan)

    # -- PrefsRemoveItem ----------------------------------------------------
    def test_prefs_remove_head_keeps_tail(self):
        src = read('SheepShaver/src/prefs.cpp')
        code = function(src, 'void PrefsRemoveItem(const char *name, int index)')
        prefix = r'''
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
enum prefs_type{TYPE_STRING,TYPE_ANY};
struct prefs_node{prefs_node*next;const char*name;prefs_type type;void*data;};
static prefs_node*the_prefs=NULL;
static prefs_node*find_node(const char*name,prefs_type type,int index=0){int i=0;
 for(prefs_node*p=the_prefs;p;p=p->next) if((type==TYPE_ANY||p->type==type)&&!strcmp(p->name,name)){if(i==index)return p;i++;}
 return NULL;}
static void add(const char*n){prefs_node*p=new prefs_node{NULL,strdup(n),TYPE_STRING,malloc(1)};
 prefs_node**t=&the_prefs;while(*t)t=&(*t)->next;*t=p;}
static int count(){int c=0;for(prefs_node*p=the_prefs;p;p=p->next)c++;return c;}
'''
        main = r'''
int main(){
 add("disk");add("rom");add("cdrom");
 PrefsRemoveItem("disk",0);
 assert(count()==2);assert(!strcmp(the_prefs->name,"rom"));
 PrefsRemoveItem("cdrom",0);assert(count()==1);
 PrefsRemoveItem("rom",0);assert(count()==0&&the_prefs==NULL);
 puts("PrefsRemoveItem head unlink keeps the rest");
}
'''
        self.check('prefs', prefix, code, main, {
            'old head drop': code.replace('the_prefs = p->next;', 'the_prefs = NULL;'),
        })

    # -- .mp3 type ----------------------------------------------------------
    def test_mp3_maps_to_mpeg_in_both_extfs_tables(self):
        for rel in ('SheepShaver/src/Unix/extfs_unix.cpp', 'SheepShaver/src/MacOSX/extfs_macosx.cpp'):
            with self.subTest(rel=rel):
                rows = re.findall(r'\{"\.mp3", FOURCC\(([^)]*)\), FOURCC\(([^)]*)\)\}', read(rel))
                self.assertEqual(rows, [("'M','P','E','G'", "'T','V','O','D'")])

    # -- open_rsrc (macOS ExtFS) -------------------------------------------
    def test_open_rsrc_creates_with_mode_and_accmode(self):
        code = function(read('SheepShaver/src/MacOSX/extfs_macosx.cpp'), 'static int open_rsrc(const char *path, int flag)')
        code = code.replace('open(rsrc_path,', 'fake_open(rsrc_path,').replace('lstat(path,', 'fake_lstat(path,')
        prefix = r'''
#include <cassert>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
const int MAX_PATH_LENGTH=1024;
static bool make_rsrc_path(const char*p,char*d,size_t cap){int n=snprintf(d,cap,"%s/..namedfork/rsrc",p);return n>=0&&(size_t)n<cap;}
static int fake_lstat(const char*,struct stat *st){memset(st,0,sizeof(*st));st->st_mode=S_IFREG|0644;return 0;}
static int calls,last_flag,last_mode;
// A two-argument call records mode -1, so a missing mode is visible.
static int fake_open(const char*,int flag,int mode=-1){calls++;last_flag=flag;last_mode=mode;
 return (flag&O_CREAT)?7:-1;}
'''
        main = r'''
int main(){
 calls=0;assert(open_rsrc("f",O_RDWR)==7);assert(calls==2&&(last_flag&O_CREAT)&&last_mode==0666);
 calls=0;assert(open_rsrc("f",O_WRONLY)==7);assert(calls==2&&last_mode==0666);
 calls=0;assert(open_rsrc("f",O_RDWR|O_NONBLOCK)==7);assert(calls==2&&(last_flag&O_NONBLOCK));
 calls=0;assert(open_rsrc("f",O_RDONLY)==-1);assert(calls==1);   // read-only never creates
 puts("open_rsrc: APFS create retry passes 0666 and uses O_ACCMODE");
}
'''
        self.check('openrsrc', prefix, code, main, {
            'no mode': code.replace('flag | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0666)',
                                    'flag | O_CREAT | O_NOFOLLOW | O_CLOEXEC)'),
            'exact flag compare': code.replace('const int accmode = flag & O_ACCMODE;', 'const int accmode = flag;'),
        })

    # -- SDL3 gamepad init after PrefsInit ---------------------------------
    def test_sdl_gamepad_not_gated_pre_prefs_init(self):
        main_src = read('SheepShaver/src/Unix/main_unix.cpp')
        init_body = function(main_src, 'static bool init_sdl()')
        self.assertNotIn('SDL_INIT_GAMEPAD', init_body,
                         'init_sdl() runs before PrefsInit() so it must not gate SDL_INIT_GAMEPAD on PrefsFindBool')
        self.assertNotIn('PrefsFindBool("gamepad")', init_body,
                         'init_sdl() runs before PrefsInit() so PrefsFindBool("gamepad") always returns false')

        sdl3_src = read('SheepShaver/src/SDL/video_sdl3.cpp')
        opt_out_fn = function(sdl3_src, 'static bool gamepad_opt_out_env(void)')
        gp_init = function(sdl3_src, 'static void gamepad_init_from_video(void)')
        self.assertIn('NS_M18_USB_HID_GAMEPAD', opt_out_fn)
        self.assertIn('PrefsFindBool("gamepad")', gp_init)
        self.assertIn('gamepad_opt_out_env()', gp_init)
        self.assertIn('SDL_INIT_GAMEPAD', gp_init)
        self.assertIn('SDL_InitSubSystem(SDL_INIT_GAMEPAD)', gp_init)

        prefix = r'''
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define SDL_INIT_GAMEPAD 1u
static bool fake_pref_gamepad = false;
static bool fake_was_init = false;
static bool fake_init_ok = true;
static int fake_init_calls = 0;
static int fake_scan_calls = 0;
static bool PrefsFindBool(const char *k) { return strcmp(k, "gamepad") == 0 ? fake_pref_gamepad : false; }
static unsigned SDL_WasInit(unsigned flags) { return (flags & SDL_INIT_GAMEPAD) && fake_was_init ? SDL_INIT_GAMEPAD : 0u; }
static bool SDL_InitSubSystem(unsigned flags) {
    if (flags & SDL_INIT_GAMEPAD) { ++fake_init_calls; if (fake_init_ok) fake_was_init = true; return fake_init_ok; }
    return false;
}
static const char *SDL_GetError() { return "mock error"; }
static void scan_and_open_first_gamepad(void) { ++fake_scan_calls; }
'''
        code = 'static bool s_gamepad_subsystem_initialized_here = false;\n' + opt_out_fn + gp_init
        main = r'''
int main() {
    unsetenv("NS_M18_USB_HID_GAMEPAD");
    fake_pref_gamepad = false; fake_was_init = false; fake_init_calls = 0; fake_scan_calls = 0;
    gamepad_init_from_video();
    assert(fake_init_calls == 0 && fake_scan_calls == 0 && !s_gamepad_subsystem_initialized_here);

    fake_pref_gamepad = true;
    setenv("NS_M18_USB_HID_GAMEPAD", "0", 1);
    gamepad_init_from_video();
    assert(fake_init_calls == 0 && fake_scan_calls == 0 && !s_gamepad_subsystem_initialized_here);

    unsetenv("NS_M18_USB_HID_GAMEPAD");
    fake_init_ok = false;
    gamepad_init_from_video();
    assert(fake_init_calls == 1 && fake_scan_calls == 0 && !s_gamepad_subsystem_initialized_here);

    fake_init_ok = true;
    gamepad_init_from_video();
    assert(fake_init_calls == 2 && fake_scan_calls == 1 && s_gamepad_subsystem_initialized_here);
    return 0;
}
'''
        self.check('gamepad_init', prefix, code, main, {
            'ignores pref': code.replace('!PrefsFindBool("gamepad")', 'false'),
            'ignores opt-out': code.replace('gamepad_opt_out_env()', 'false'),
            'scans on init failure': code.replace('\t\t\treturn;\n\t\t}', '\t\t}', 1),
        })

    # -- Snapshot glue aperture page validation (sheepshaver_glue.cpp) ------
    def test_snapshot_glue_apertures_load_validates_pages_atomically(self):
        glue = read('SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp')
        irp_hdr = read('SheepShaver/src/include/ns_irp_redirect.h')
        code = (
            function(irp_hdr, 'static inline bool ns_irp_redirect_live_pa_valid(')
            + function(glue, 'static bool ss_snapshot_guest_ram_page_valid(')
            + function(glue, 'extern "C" bool ss_snapshot_glue_apertures_load(')
        )
        prefix = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif
typedef uint32_t uint32;
typedef uint16_t uint16;
typedef uint8_t uint8;
typedef uintptr_t uintptr;
static const uint32_t NS_IRP_REDIRECT_FORGE_BASE = 0x68ff4000u;
static const uint32_t NS_IRP_REDIRECT_PAGE_SIZE = 0x1000u;
enum { NS_EDP_REDIRECT_FORGE_EDP = 0x68fff000u, NS_EDP_REDIRECT_PAGE = 0x1000u };
static uint32 RAMBase = 0x00100000u;
static uint32 RAMSize = 0x01000000u; // [0x00100000, 0x01100000)
static uintptr VMBaseDiff = 0;
static uint8_t fake_kd[16] = {};
static uint8_t fake_sub[16] = {};
static uint8 *Mac2HostAddr(uint32 a) { return a == 0x68ffe000u ? fake_kd : fake_sub; }
static bool ss_snap_get_u32(const uint8_t *buf, size_t len, size_t *pos, uint32 *out) {
    if (!buf || !pos || !out || *pos + 4u > len) return false;
    *out = (uint32)buf[*pos] | ((uint32)buf[*pos + 1] << 8) |
           ((uint32)buf[*pos + 2] << 16) | ((uint32)buf[*pos + 3] << 24);
    *pos += 4u;
    return true;
}
static void ss_snapshot_forge_kernel_geometry(uint32_t *kb, uint32_t *ks, uint32_t *sb, uint32_t *ss) {
    *kb = 0x68ffe000u; *ks = 16u; *sb = 0x68ff0000u; *ss = 16u;
}
static uint32 g_nw_live_kdp = 0, g_nk_ext_vector_live = 0, g_ns_trampoline_processor_info = 0;
static bool g_ss_nk_identity_seeded = true;
static bool ns_coherent_vmon_active = false, g_nw_ecb_republish_done = false, g_nw_hwinfo_publish_done = false;
static bool g_nw_dtbase_done = false, g_nw_uit_done = false, g_nw_native_driver_bridge_published = false;
static bool g_ns_lowmem_alias_done = false, g_ns_irp_alias_done = false, g_ns_legacy_inforecord_not_applicable = false;
static bool g_ns_processor_info_not_applicable = false, g_ns_lowmem_zero_latched = false;
static bool ns_m18_legacy_inforecord_aliased = false, g_ns_processor_info_published = false;
static bool ns_m18_sysinfo_published = false, g_ns_context_alias_topup_done = false, g_ns_forge_topup_done = false;
static int g_ns_vm_page_coord_state = -1;
static uint16 g_ns_ipl_mirror_last_live = 0, g_ns_ipl_mirror_last_forge = 0;
static uint32_t ns_kdp_inforec_alias_live_kdp = 0, ns_irp_redirect_live_irp = 0;
static uint64_t ns_m18_natmem_emu_base = 0;
static uint32_t g_ss_restore_kmem_base = 0, g_ss_restore_shmem_base = 0, g_ss_restore_htab_base = 0;
static int ns_m18_vm_shadow_active_flag = 0;
static bool ns_xlate_armed = false;
static int edp_restore_calls = 0;
struct FakeCpu {
    uint32 sdr1_reg() const { return 0; }
    uint32 bat_reg(int) const { return 0; }
    void invalidate_cache() {}
};
struct NsCpuRef {
    FakeCpu c;
    operator bool() const { return true; }
    FakeCpu *operator->() { return &c; }
};
static bool MachineProfileIsNewWorld() { return true; }
static bool MachineFrontierGate(const char *) { return false; }
static bool MachineEnvFlag(const char *) { return false; }
static void ss_snapshot_seed_nk_identity(uint32_t) {}
static void ns_m18_bat_arena_notify_bat(uint32, uint32) {}
static void ns_m18_natmem_emu_topup(uint32, uint32) {}
static void ns_m18_lowmem_alias(bool) {}
static bool ns_m18_irp_alias_enabled() { return false; }
static void ns_irp_redirect_note_reset() {}
static uint32 ReadMacInt32(uint32) { return 1u; }
static void WriteMacInt32(uint32, uint32) {}
static void ns_m18_irp_alias(uint32) {}
static bool ns_wp3_edp_one_page() { return false; }
static void ns_edp_redirect_arm_stage6() {}
static void ns_edp_redirect_restore_active(uint32_t, uint64_t, uint8 *, uint8 *, uint8 *, bool) {
    ++edp_restore_calls;
}
static void ns_xlate_edp_route_changed() {}
static void ns_xlate_flush(const char *) {}
static void ppc_jit_aarch64_flush() {}
'''
        main = r'''
static std::vector<uint8_t> make_pkt(uint32 live_kdp, uint32 kdp_ir, uint32 irp_live, uint32 edp_live) {
    std::vector<uint8_t> b(52u + 32u, 0u);
    auto put = [&](size_t i, uint32 v) {
        b[i*4+0] = (uint8_t)(v & 0xffu); b[i*4+1] = (uint8_t)((v >> 8) & 0xffu);
        b[i*4+2] = (uint8_t)((v >> 16) & 0xffu); b[i*4+3] = (uint8_t)((v >> 24) & 0xffu);
    };
    put(0, 2u); put(1, 0u); put(2, live_kdp); put(3, 0x5555u);
    put(4, kdp_ir); put(5, irp_live); put(6, edp_live); put(7, 0x1234u);
    put(8, 0u); put(9, 0x68ffe000u); put(10, 16u); put(11, 0x68ff0000u); put(12, 16u);
    return b;
}
static void expect_reject(uint32 live_kdp, uint32 kdp_ir, uint32 irp_live, uint32 edp_live) {
    g_nw_live_kdp = 0xaaaaaaaau; g_nk_ext_vector_live = 0xbbbbbbbbu;
    ns_kdp_inforec_alias_live_kdp = 0xccccccccu; edp_restore_calls = 0;
    auto pkt = make_pkt(live_kdp, kdp_ir, irp_live, edp_live);
    assert(!ss_snapshot_glue_apertures_load(pkt.data(), pkt.size()));
    assert(g_nw_live_kdp == 0xaaaaaaaau && g_nk_ext_vector_live == 0xbbbbbbbbu);
    assert(ns_kdp_inforec_alias_live_kdp == 0xccccccccu && edp_restore_calls == 0);
}
int main() {
    auto ok0 = make_pkt(0u, 0u, 0u, 0u);
    assert(ss_snapshot_glue_apertures_load(ok0.data(), ok0.size()));
    auto ok1 = make_pkt(0x00200000u, 0x00200000u, 0x00100000u, 0x010ff000u);
    edp_restore_calls = 0;
    assert(ss_snapshot_glue_apertures_load(ok1.data(), ok1.size()));
    assert(g_nw_live_kdp == 0x00200000u && ns_kdp_inforec_alias_live_kdp == 0x00200000u && edp_restore_calls == 1);
    // live_kdp: needs pre_bytes=0x1000, post_bytes=0x1000, page aligned
    expect_reject(0x00100000u, 0u, 0u, 0u);   // missing pre page
    expect_reject(0x00200004u, 0u, 0u, 0u);   // unaligned
    expect_reject(0x01100000u, 0u, 0u, 0u);   // past RAM
    // kdp_inforec_kdp
    expect_reject(0u, 0x00100000u, 0u, 0u);
    expect_reject(0u, 0x01100000u, 0u, 0u);
    // irp_live
    expect_reject(0u, 0u, 0x00100100u, 0u);
    expect_reject(0u, 0u, 0x68ff4000u, 0u);
    expect_reject(0u, 0u, 0x01100000u, 0u);
    // edp_live (including Forge window rejection even when RAM spans it + OOB NATMEM escape)
    expect_reject(0u, 0u, 0u, 0x00100008u);
    expect_reject(0u, 0u, 0u, 0x01100000u);
    expect_reject(0u, 0u, 0u, 0xf0000000u);
    {
        const uint32 saved_base = RAMBase, saved_size = RAMSize;
        RAMBase = 0x68000000u;
        RAMSize = 0x02000000u; // covers NS_EDP_REDIRECT_FORGE_EDP (0x68fff000)
        expect_reject(0u, 0u, 0u, NS_EDP_REDIRECT_FORGE_EDP);
        RAMBase = saved_base;
        RAMSize = saved_size;
    }
    puts("ss_snapshot_glue_apertures_load: validates pages atomically");
}
'''
        self.check('glue_apertures', prefix, code, main, {
            'skips live_kdp check': code.replace(
                '!ss_snapshot_guest_ram_page_valid(live_kdp, 0x1000u, 0x1000u)', 'false'),
            'skips kdp_inforec_kdp check': code.replace(
                '!ss_snapshot_guest_ram_page_valid(kdp_inforec_kdp, 0x1000u, 0x1000u)', 'false'),
            'skips irp_live check': code.replace(
                '!ns_irp_redirect_live_pa_valid(irp_live, (uint32_t)RAMBase, (uint32_t)RAMSize)', 'false'),
            'skips edp_live forge check': code.replace(
                'edp_live == (uint32_t)NS_EDP_REDIRECT_FORGE_EDP', 'false'),
            'skips edp_live ram check': code.replace(
                '!ss_snapshot_guest_ram_page_valid(edp_live, 0u, NS_EDP_REDIRECT_PAGE)', 'false'),
        }, extra=('-Wno-unused-function',))

    # -- EtherLoadSnapshotState dlpi_guest validation (ether.cpp) -----------
    def test_ether_load_snapshot_state_validates_dlpi_guest(self):
        ether = read('SheepShaver/src/ether.cpp')
        code = function(ether, 'extern bool EtherLoadSnapshotState(')
        prefix = r'''
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>
#include "device_state_codec.h"
typedef uint32_t uint32;
typedef int32_t int32;
typedef uint8_t uint8;
#define EMULATED_PPC 1
#define SIZEOF_VOID_P 8
#define REAL_ADDRESSING 0
struct DLPIStream { uint8_t payload[64]; };
static uint32 RAMBase = 0x00100000u;
static uint32 RAMSize = 0x00100000u; // [0x00100000, 0x00200000)
static uint32 fake_mmio_addr = 0x00180000u;
static bool vm_is_mmio(uint32 a) { return a == fake_mmio_addr; }
static int mac2host_calls = 0;
static uint8_t fake_dlpi_storage[sizeof(DLPIStream)];
static uint8 *Mac2HostAddr(uint32) { ++mac2host_calls; return fake_dlpi_storage; }
static bool ether_driver_opened = false;
static uint8 hardware_address[6] = {};
static DLPIStream *dlpi_stream_list = NULL;
static uint32 ether_packet = 0;
static int n_ether_packets = 0;
static uint32 allocb_tvect, freemsg_tvect, copyb_tvect, dupmsg_tvect;
static uint32 getq_tvect, putq_tvect, putnext_tvect, putnextctl1_tvect;
static uint32 canputnext_tvect, qreply_tvect, flushq_tvect, msgdsize_tvect;
static uint32 otenterint_tvect, otleaveint_tvect, mi_open_comm_tvect, mi_close_comm_tvect, mi_next_ptr_tvect;
static int32 num_wput, num_error_acks, num_tx_packets, num_tx_raw_packets;
static int32 num_tx_normal_packets, num_tx_buffer_full, num_rx_packets, num_ether_irq;
static int32 num_unitdata_ind, num_rx_fastpath, num_rx_no_mem, num_rx_dropped;
static int32 num_rx_stream_not_ready, num_rx_no_unitdata_mem;
'''
        main = r'''
static std::vector<uint8_t> make_state(uint32 dlpi_guest) {
    DeviceStateWriter w;
    uint8 hw[6] = {1,2,3,4,5,6};
    assert(w.WriteU32(1u) && w.WriteBool(true) && w.WriteBytes(hw, 6u) &&
           w.WriteU32(dlpi_guest) && w.WriteU32(0u));
    for (int i = 0; i < 18; ++i) assert(w.WriteU32(0u));
    for (int i = 0; i < 14; ++i) assert(w.WriteI32(0));
    return w.Data();
}
static void expect_reject(uint32 dlpi_guest) {
    ether_driver_opened = false;
    dlpi_stream_list = NULL;
    mac2host_calls = 0;
    auto buf = make_state(dlpi_guest);
    assert(!EtherLoadSnapshotState(buf.data(), buf.size(), NULL));
    assert(!ether_driver_opened && dlpi_stream_list == NULL && mac2host_calls == 0);
}
int main() {
    auto ok0 = make_state(0u);
    mac2host_calls = 0;
    assert(EtherLoadSnapshotState(ok0.data(), ok0.size(), NULL));
    assert(ether_driver_opened && dlpi_stream_list == NULL && mac2host_calls == 0);

    auto ok1 = make_state(RAMBase + RAMSize - (uint32)sizeof(DLPIStream));
    mac2host_calls = 0;
    assert(EtherLoadSnapshotState(ok1.data(), ok1.size(), NULL));
    assert(dlpi_stream_list == (DLPIStream *)fake_dlpi_storage && mac2host_calls == 1);

    expect_reject(RAMBase + 2u);                                      // unaligned
    expect_reject(RAMBase - 4u);                                      // below RAMBase
    expect_reject(RAMBase + RAMSize - (uint32)sizeof(DLPIStream) + 4u); // straddles top
    expect_reject(0x80000000u);                                       // outside RAM
    expect_reject(fake_mmio_addr);                                    // MMIO window
    puts("EtherLoadSnapshotState: validates dlpi_guest atomically");
}
'''
        inc = str(ROOT / 'SheepShaver/src/include')
        self.check('ether_load', prefix, code, main, {
            'skips align check': code.replace('(dlpi_guest & 3u) != 0u', 'false'),
            'skips upper RAM bound': code.replace('dlpi_hi > ram_hi', 'false'),
            'skips lower RAM bound': code.replace('dlpi_lo < ram_lo', 'false'),
            'skips vm_is_mmio check': code.replace('if (vm_is_mmio(dlpi_guest))', 'if (false)'),
        }, extra=('-I' + inc,))

    # -- ATI PM4 deferred depth clear preflight (ati_pm4_runtime.cpp) -------
    def test_ati_pm4_depth_clear_preflights_before_defer(self):
        hdr = read('SheepShaver/src/include/dev_ati_rage128_probe.h')
        rt = read('SheepShaver/src/Unix/ati_pm4_runtime.cpp')
        code = (
            function(hdr, 'static inline uint64_t AtiRage128TiledByteOffset(uint32_t pitch_bytes,\n'
                          '                                                 uint32_t x_bytes,\n'
                          '                                                 uint32_t y)\n{')
            + function(hdr, 'static inline bool AtiRage128DepthClearFits(')
            + function(rt, 'static AtiRage128ProbeDepthClearDisposition ati_pm4_depth_clear(')
        )
        prefix = r'''
#include <atomic>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <new>
#include <stdexcept>
#include <vector>
enum AtiRage128ProbeDepthClearDisposition {
    ATI_RAGE128_DEPTH_CLEAR_REJECTED = 0,
    ATI_RAGE128_DEPTH_CLEAR_EXECUTED = 1,
    ATI_RAGE128_DEPTH_CLEAR_DEFERRED = 2
};
enum AtiRage128ProbePrimFlushReason { ATI_RAGE128_PRIM_FLUSH_REASONS = 4 };
enum { ATI_PM4_HOST_COMMAND_DRAW = 0, ATI_PM4_HOST_COMMAND_DEPTH_CLEAR = 1 };
static const uint32_t PCI_ATI_DISPLAY_BAR0_BASE = 0x90000000u;
static const uint64_t PCI_ATI_DISPLAY_APER_SIZE = 1024u;
static const size_t ATI_PM4_HOST_DEFER_MAX = 8u;
struct DepthClearCmd {
    uint8_t *vram; uint64_t vram_size; uint32_t byte_offset, pitch_pixels, bytes_per_pixel;
    bool tiled; uint16_t x, y, width, height; uint32_t depth;
};
struct AtiPM4HostOwnedCommand { int kind; DepthClearCmd depth_clear; };
static bool ati_pm4_host_defer = true, ati_pm4_host_defer_flushing = false;
static bool ati_apertures_on = true, fb_aperture_mapped = true;
static std::vector<AtiPM4HostOwnedCommand> ati_pm4_host_defer_queue;
static std::vector<int> ati_pm4_host_async_pending;
static std::atomic<uint64_t> ati_pm4_host_defer_ownership_fallback(0), ati_pm4_host_defer_enqueued(0), ati_pm4_host_defer_queued(0);
static uint8_t fake_vram[1024];
static void *Mac2HostAddr(uint32_t) { return fake_vram; }
static void ati_pm4_host_async_record_owned_command() {}
static void ati_pm4_host_defer_flush(void *, AtiRage128ProbePrimFlushReason, void *) {}
static AtiRage128ProbeDepthClearDisposition ati_pm4_depth_clear_cpu(
    void *, uint32_t, uint32_t, uint32_t, bool, uint16_t, uint16_t, uint16_t, uint16_t, uint32_t) {
    return ATI_RAGE128_DEPTH_CLEAR_EXECUTED;
}
'''
        main = r'''
int main() {
    ati_pm4_host_defer_queue.clear();
    AtiPM4HostOwnedCommand draw = {};
    draw.kind = ATI_PM4_HOST_COMMAND_DRAW;
    ati_pm4_host_defer_queue.push_back(draw);

    // Valid linear depth clear (fits inside 1024B aperture) -> deferred.
    assert(ati_pm4_depth_clear(NULL, 0u, 16u, 2u, false, 0, 0, 16, 16, 0xffffu) ==
           ATI_RAGE128_DEPTH_CLEAR_DEFERRED);
    assert(ati_pm4_host_defer_queue.size() == 2u);

    // OOB linear depth clear -> rejected WITHOUT enqueueing!
    assert(ati_pm4_depth_clear(NULL, 512u, 16u, 2u, false, 0, 0, 16, 17, 0xffffu) ==
           ATI_RAGE128_DEPTH_CLEAR_REJECTED);
    assert(ati_pm4_host_defer_queue.size() == 2u);

    // Narrow-pitch tiled OOB via prev_tile_bottom: pitch=8 (16B/row), offset=64,
    // y=0, h=17 -> y_bottom=16 ends at 64+272=336 (fits), but prev_tile_bottom=15
    // ends at 64+976=1040 > 1024 (OOB!) -> must reject WITHOUT enqueueing!
    assert(ati_pm4_depth_clear(NULL, 64u, 8u, 2u, true, 0, 0, 8, 17, 0xffffu) ==
           ATI_RAGE128_DEPTH_CLEAR_REJECTED);
    assert(ati_pm4_host_defer_queue.size() == 2u);

    // Narrow-pitch tiled that fits (offset=48 -> 48+976=1024) -> deferred.
    assert(ati_pm4_depth_clear(NULL, 48u, 8u, 2u, true, 0, 0, 8, 17, 0xffffu) ==
           ATI_RAGE128_DEPTH_CLEAR_DEFERRED);
    assert(ati_pm4_host_defer_queue.size() == 3u);
    puts("ati_pm4_depth_clear: preflights OOB clears before defer queue");
}
'''
        self.check('ati_depth_clear', prefix, code, main, {
            'skips DepthClearFits preflight': code.replace(
                '!AtiRage128DepthClearFits(PCI_ATI_DISPLAY_APER_SIZE, byte_offset,\n\t        pitch_pixels, bytes_per_pixel, tiled, x, y, width, height)',
                'false'),
            'skips prev_tile_bottom check': code.replace(
                'if ((y_bottom / 16u) > ((uint32_t)y / 16u))', 'if (false)'),
        })


if __name__ == '__main__':
    unittest.main()
