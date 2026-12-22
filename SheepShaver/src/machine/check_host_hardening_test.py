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

ROOT = Path(__file__).resolve().parents[3]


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


if __name__ == '__main__':
    unittest.main()
