"""Real SDL event dispatch regression; no video, sockets, emulator or guest.

Only a synchronization signal is inserted in the extracted production cut.
SDL supplies event-watch locking, filtering and the actual queue. Snapshot values
are host models; they make no guest or complete translation-unit compile claim.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

import test_input_phase as phase_tests
from test_input_phase import ROOT, function, optional_sdl_vnc_flags


def fixture(source):
    state = source[source.index('static std::mutex ns_phase_mutex;'):
                   source.index('#endif', source.index('static void ns_phase_push_failed'))]
    # Signal after successful reservation, still inside the production lock.
    # The local watcher already holds real SDL dispatch synchronization.
    needle = 'if (!record) return;'
    assert state.count(needle) == 1
    state = state.replace(needle, needle + '\n        marker_reserved.store(true);')
    owners = '\n'.join(function(source, name) for name in
                       ('VNCInputPhaseForeign', 'VNCInputPhaseMarker', 'VNCInputPhaseKey'))
    pre = r'''
#define HAVE_LIBVNCSERVER 1
#include <SDL3/SDL.h>
#include <rfb/rfb.h>
#include "ns_input_phase_transport.h"
#include <mutex>
#include <atomic>
#include <thread>
#include <cassert>
#include <string>
#define VNC_SYNTHETIC_INPUT_ID 0x564e4300u
#undef KMOD_NONE
#define KMOD_NONE SDL_KMOD_NONE
static SDL_Keymod vnc_mod_state=KMOD_NONE;
static std::atomic<bool> marker_reserved{false}, watch_entered{false};
bool NSInputPhaseEnabled(){return true;}
static NSInputPhaseSnapshot snapshot{0,0,0,0,0,1,0,1,0,0,true,true};
bool NSInputPhaseSnapshotRead(NSInputPhaseSnapshot *s){*s=snapshot;return s->valid;}
'''
    main = r'''
static bool SDLCALL watch(void *, SDL_Event *e) {
    if (e->type==SDL_EVENT_KEY_DOWN) {
        watch_entered.store(true);
        while (!marker_reserved.load()) std::this_thread::yield();
        VNCInputPhaseForeign(); // Exact production helper, inside real SDL dispatch.
        fprintf(stderr,"foreign watcher obtained phase lock\n");
    }
    return true;
}
static bool SDLCALL reject(void *foreign, SDL_Event *) {
    // Reentrant real SDL filter proves publication holds no phase mutex and
    // failure reacquisition preserves the first foreign-input refusal.
    if (foreign) VNCInputPhaseForeign();
    return false;
}
static SDL_Event pop_marker() {
    SDL_Event e{};
    assert(SDL_PeepEvents(&e,1,SDL_GETEVENT,ns_phase_event,ns_phase_event)==1);
    assert(e.user.data1==&ns_phase_transport.records[ns_phase_transport.read]);
    return e;
}
int main(int argc,char **argv) {
    assert(argc==2 && SDL_Init(SDL_INIT_EVENTS));
    ns_phase_event=SDL_RegisterEvents(1); assert(ns_phase_event);
    strcpy(ns_phase_run,"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    auto *client=reinterpret_cast<rfbClientPtr>(uintptr_t(1));
    std::string begin="NS-INPUT-PHASE/1 "+std::string(ns_phase_run)+" begin 1 -";
    const std::string mode=argv[1];
    if (mode=="concurrent") {
        assert(SDL_AddEventWatch(watch,nullptr));
        std::thread local([]{
            SDL_Event e{}; e.type=SDL_EVENT_KEY_DOWN;
            assert(SDL_PushEvent(&e)); fprintf(stderr,"local push complete\n");
        });
        while (!watch_entered.load()) std::this_thread::yield();
        std::thread marker([&]{
            ns_phase_cut(begin.data(),begin.size(),client);
            fprintf(stderr,"marker push complete\n");
        });
        local.join(); marker.join();
        assert(!strcmp(ns_phase_transport.failure,"local-or-wheel-input"));
        assert(ns_phase_transport.used==1 && ns_phase_transport.read==0);
        auto e=pop_marker(); assert(VNCInputPhaseMarker(e));
        assert(ns_phase_transport.read==1);
        assert(!strcmp(ns_phase_transport.failure,"local-or-wheel-input"));
        SDL_RemoveEventWatch(watch,nullptr);
    } else if (mode=="filter" || mode=="foreign-filter") {
        SDL_SetEventFilter(reject,mode=="foreign-filter" ? &snapshot : nullptr);
        ns_phase_cut(begin.data(),begin.size(),client);
        const char *expected=mode=="filter" ? "marker-push" : "local-or-wheel-input";
        assert(ns_phase_transport.failure && !strcmp(ns_phase_transport.failure,expected));
        assert(ns_phase_transport.used==1 && ns_phase_transport.read==0);
        ns_phase_push_failed("later-input-push");
        assert(!strcmp(ns_phase_transport.failure,expected));
        SDL_Event e{};
        assert(SDL_PeepEvents(&e,1,SDL_GETEVENT,ns_phase_event,ns_phase_event)==0);
        fprintf(stderr,"no marker queued or consumed; first failure %s\n",expected);
    } else {
        assert(mode=="control");
        ns_phase_cut(begin.data(),begin.size(),client);
        auto e=pop_marker(); assert(VNCInputPhaseMarker(e));
        for (bool down : {true,false}) {
            ns_phase_source_key(client,down,SDLK_A);
            SDL_Event key{}; key.type=down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            key.key.which=VNC_SYNTHETIC_INPUT_ID; key.key.key=SDLK_A;
            assert(SDL_PushEvent(&key));
            SDL_Event queued{};
            assert(SDL_PeepEvents(&queued,1,SDL_GETEVENT,key.type,key.type)==1);
            VNCInputPhaseKey(queued,true);
        }
        snapshot.a=snapshot.e=snapshot.d=2; snapshot.talk=2; snapshot.ordinal=2;
        std::string end="NS-INPUT-PHASE/1 "+std::string(ns_phase_run)+" end 1 "+std::string(64,'b');
        ns_phase_cut(end.data(),end.size(),client);
        e=pop_marker(); assert(VNCInputPhaseMarker(e));
        assert(!ns_phase_transport.failure && ns_phase_transport.used==4 && ns_phase_transport.read==4);
        assert(ns_phase_transport.consumed_keys==2 && ns_phase_transport.acknowledged_tx==1);
        assert(!ns_phase_transport.source_active && !ns_phase_transport.consumer_active);
    }
    SDL_Quit(); fprintf(stderr,"PASS %s real SDL\n",argv[1]);
}
'''
    return pre + state + owners + main


class RealSDL(unittest.TestCase):
    def test_marker_local_watcher_and_controls(self):
        source=(ROOT/'SheepShaver/src/SDL/vnc_server.cpp').read_text()
        flags=optional_sdl_vnc_flags(self, libs=True)
        with tempfile.TemporaryDirectory(prefix='phase-real-sdl-') as directory:
            path=Path(directory); cpp=path/'test.cpp'; cpp.write_text(fixture(source))
            build=subprocess.run(['c++','-std=c++17','-Wall','-Wextra','-Werror',
                '-I'+str(ROOT/'SheepShaver/src/include'),str(cpp),'-o',str(path/'test'),*flags],
                capture_output=True,text=True, timeout=120)
            self.assertEqual(build.returncode,0,build.stdout+build.stderr)
            for mode in ('control','concurrent','filter','foreign-filter'):
                with self.subTest(mode=mode):
                    run=subprocess.run([str(path/'test'),mode],capture_output=True,text=True,timeout=4)
                    self.assertEqual(run.returncode,0,run.stdout+run.stderr)
                    self.assertIn('PASS '+mode+' real SDL',run.stderr)
                    if mode=='control': self.assertIn('status=accounted',run.stderr)
                    if mode=='concurrent': self.assertIn('status=local-or-wheel-input',run.stderr)


class OptionalDependencies(unittest.TestCase):
    # Exercise both integration entry points, rather than just the helper, so
    # moving a compile into the prerequisite handling cannot hide a failure.
    entries = ((phase_tests.Production, 'test_real_vnc_owners', False),
               (RealSDL, 'test_marker_local_watcher_and_controls', True))

    def test_missing_pkg_config_is_unmeasured(self):
        for owner, name, _ in self.entries:
            with self.subTest(entry=name), mock.patch('test_input_phase.shutil.which', return_value=None), \
                    mock.patch('subprocess.run') as run:
                with self.assertRaisesRegex(unittest.SkipTest, 'UNMEASURED: pkg-config not available'):
                    getattr(owner(name), name)()
                run.assert_not_called()

    def test_missing_metadata_is_unmeasured(self):
        for owner, name, libs in self.entries:
            for package in ('sdl3', 'libvncserver'):
                with self.subTest(entry=name, package=package), \
                        mock.patch('test_input_phase.shutil.which', return_value='/fixture/pkg-config'), \
                        mock.patch('subprocess.run', return_value=subprocess.CompletedProcess(
                            [], 1, '', "Package '"+package+"' not found")) as run:
                    with self.assertRaisesRegex(unittest.SkipTest, 'UNMEASURED:.*'+package):
                        getattr(owner(name), name)()
                    run.assert_called_once_with(
                        ['/fixture/pkg-config', '--cflags', *(['--libs'] if libs else []),
                         'sdl3', 'libvncserver'], capture_output=True, text=True, timeout=120)

    def test_compile_failure_remains_failure(self):
        for owner, name, _ in self.entries:
            with self.subTest(entry=name), \
                    mock.patch('test_input_phase.shutil.which', return_value='/fixture/pkg-config'), \
                    mock.patch('subprocess.run', side_effect=[
                        subprocess.CompletedProcess([], 0, '-I/fixture/include', ''),
                        subprocess.CompletedProcess([], 1, '', 'fixture compile failure')]) as run:
                with self.assertRaisesRegex(AssertionError, 'fixture compile failure'):
                    getattr(owner(name), name)()
                self.assertEqual(run.call_count, 2)
                self.assertEqual(run.call_args.args[0][0], 'c++')
                self.assertIn('-I/fixture/include', run.call_args.args[0])


if __name__=='__main__':
    unittest.main()
