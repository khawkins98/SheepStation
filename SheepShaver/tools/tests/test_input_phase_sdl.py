"""Real SDL3 event dispatch regression for ns_input_phase_transport.h.

No VNC library, video, sockets, emulator or guest. SDL3 supplies event-watch
locking, filtering and the actual queue; snapshot values are host models.
"""
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest import mock

import test_input_phase as phase_tests
from test_input_phase import ROOT, optional_sdl_flags


FIXTURE = r'''
#include <SDL3/SDL.h>
#include "ns_input_phase_transport.h"
#include <atomic>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

#define VNC_SYNTHETIC_INPUT_ID 0x564e4300u

static std::mutex ns_phase_mutex;
static ns_input_phase::Transport ns_phase_transport;
static Uint32 ns_phase_event = 0;
static char ns_phase_run[33] = {};
static std::atomic<bool> marker_reserved{false}, watch_entered{false};
static NSInputPhaseSnapshot snapshot{0,0,0,0,0,1,0,1,0,0,true,true};

static void ns_phase_fail_foreign() {
    std::lock_guard<std::mutex> lock(ns_phase_mutex);
    if (ns_phase_transport.consumer_active || ns_phase_transport.source_active)
        ns_phase_transport.fail("local-or-wheel-input");
}

static void ns_phase_push_failed(const char *why) {
    std::lock_guard<std::mutex> lock(ns_phase_mutex);
    ns_phase_transport.fail(why);
}

static void ns_phase_push_control(const char *line, uint64_t client) {
    ns_input_phase::Control control{};
    assert(ns_input_phase::parse(line, (unsigned)std::strlen(line), ns_phase_run, control));
    ns_input_phase::Record *record = nullptr;
    {
        std::lock_guard<std::mutex> lock(ns_phase_mutex);
        record = ns_phase_transport.append(control.kind, client, control.tx, 0, false, control.endpoint);
        if (!record) return;
        marker_reserved.store(true);
    }
    SDL_Event event{};
    event.type = ns_phase_event;
    event.user.data1 = record;
    if (!SDL_PushEvent(&event))
        ns_phase_push_failed("marker-push");
}

static ns_input_phase::Receipt ns_phase_consume_marker(const SDL_Event &event) {
    assert(event.type == ns_phase_event);
    std::lock_guard<std::mutex> lock(ns_phase_mutex);
    return ns_phase_transport.consume_marker(
        static_cast<ns_input_phase::Record *>(event.user.data1), snapshot);
}

static void ns_phase_consume_key(const SDL_Event &event, bool translated) {
    std::lock_guard<std::mutex> lock(ns_phase_mutex);
    if (event.key.which != (SDL_KeyboardID)VNC_SYNTHETIC_INPUT_ID) {
        if (ns_phase_transport.consumer_active || ns_phase_transport.source_active)
            ns_phase_transport.fail("local-key");
    } else {
        ns_phase_transport.consume_key((uint32_t)event.key.key,
            event.type == SDL_EVENT_KEY_DOWN, translated);
    }
}

static bool SDLCALL watch(void *, SDL_Event *e) {
    if (e->type == SDL_EVENT_KEY_DOWN) {
        watch_entered.store(true);
        while (!marker_reserved.load()) std::this_thread::yield();
        ns_phase_fail_foreign();
        fprintf(stderr, "foreign watcher obtained phase lock\n");
    }
    return true;
}

static bool SDLCALL reject(void *foreign, SDL_Event *) {
    if (foreign) ns_phase_fail_foreign();
    return false;
}

static SDL_Event pop_marker() {
    SDL_Event e{};
    assert(SDL_PeepEvents(&e, 1, SDL_GETEVENT, ns_phase_event, ns_phase_event) == 1);
    assert(e.user.data1 == &ns_phase_transport.records[ns_phase_transport.read]);
    return e;
}

int main(int argc, char **argv) {
    assert(argc == 2 && SDL_Init(SDL_INIT_EVENTS));
    ns_phase_event = SDL_RegisterEvents(1); assert(ns_phase_event);
    std::strcpy(ns_phase_run, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");
    const uint64_t client = 1;
    std::string begin = "NS-INPUT-PHASE/1 " + std::string(ns_phase_run) + " begin 1 -";
    const std::string mode = argv[1];
    if (mode == "concurrent") {
        assert(SDL_AddEventWatch(watch, nullptr));
        std::thread local([] {
            SDL_Event e{}; e.type = SDL_EVENT_KEY_DOWN;
            assert(SDL_PushEvent(&e)); fprintf(stderr, "local push complete\n");
        });
        while (!watch_entered.load()) std::this_thread::yield();
        std::thread marker([&] {
            ns_phase_push_control(begin.c_str(), client);
            fprintf(stderr, "marker push complete\n");
        });
        local.join(); marker.join();
        assert(!std::strcmp(ns_phase_transport.failure, "local-or-wheel-input"));
        assert(ns_phase_transport.used == 1 && ns_phase_transport.read == 0);
        auto e = pop_marker();
        auto r = ns_phase_consume_marker(e);
        assert(!std::strcmp(r.status, "local-or-wheel-input"));
        assert(ns_phase_transport.read == 1);
        fprintf(stderr, "status=%s\n", r.status);
        SDL_RemoveEventWatch(watch, nullptr);
    } else if (mode == "filter" || mode == "foreign-filter") {
        SDL_SetEventFilter(reject, mode == "foreign-filter" ? &snapshot : nullptr);
        ns_phase_push_control(begin.c_str(), client);
        const char *expected = mode == "filter" ? "marker-push" : "local-or-wheel-input";
        assert(ns_phase_transport.failure && !std::strcmp(ns_phase_transport.failure, expected));
        assert(ns_phase_transport.used == 1 && ns_phase_transport.read == 0);
        ns_phase_push_failed("later-input-push");
        assert(!std::strcmp(ns_phase_transport.failure, expected));
        SDL_Event e{};
        assert(SDL_PeepEvents(&e, 1, SDL_GETEVENT, ns_phase_event, ns_phase_event) == 0);
        fprintf(stderr, "no marker queued or consumed; first failure %s\n", expected);
    } else {
        assert(mode == "control");
        ns_phase_push_control(begin.c_str(), client);
        auto e = pop_marker();
        auto r = ns_phase_consume_marker(e);
        assert(!std::strcmp(r.status, "begun"));
        for (bool down : {true, false}) {
            {
                std::lock_guard<std::mutex> lock(ns_phase_mutex);
                assert(ns_phase_transport.append(ns_input_phase::key, client, 0, SDLK_A, down));
            }
            SDL_Event key{}; key.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            key.key.which = VNC_SYNTHETIC_INPUT_ID; key.key.key = SDLK_A;
            assert(SDL_PushEvent(&key));
            SDL_Event queued{};
            assert(SDL_PeepEvents(&queued, 1, SDL_GETEVENT, key.type, key.type) == 1);
            ns_phase_consume_key(queued, true);
        }
        snapshot.a = snapshot.e = snapshot.d = 2; snapshot.talk = 2; snapshot.ordinal = 2;
        std::string end = "NS-INPUT-PHASE/1 " + std::string(ns_phase_run) + " end 1 " + std::string(64, 'b');
        ns_phase_push_control(end.c_str(), client);
        e = pop_marker();
        r = ns_phase_consume_marker(e);
        fprintf(stderr, "status=%s\n", r.status);
        assert(!ns_phase_transport.failure && ns_phase_transport.used == 4 && ns_phase_transport.read == 4);
        assert(ns_phase_transport.consumed_keys == 2 && ns_phase_transport.acknowledged_tx == 1);
        assert(!ns_phase_transport.source_active && !ns_phase_transport.consumer_active);
    }
    SDL_Quit();
    fprintf(stderr, "PASS %s real SDL\n", argv[1]);
}
'''


class RealSDL(unittest.TestCase):
    def test_marker_local_watcher_and_controls(self):
        flags = optional_sdl_flags(self, libs=True)
        with tempfile.TemporaryDirectory(prefix='phase-real-sdl-') as directory:
            path = Path(directory); cpp = path / 'test.cpp'; cpp.write_text(FIXTURE)
            build = subprocess.run(['c++', '-std=c++17', '-pthread', '-Wall', '-Wextra', '-Werror',
                '-I' + str(ROOT / 'SheepShaver/src/include'), str(cpp), '-o', str(path / 'test'), *flags],
                capture_output=True, text=True, timeout=120)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            for mode in ('control', 'concurrent', 'filter', 'foreign-filter'):
                with self.subTest(mode=mode):
                    run = subprocess.run([str(path / 'test'), mode], capture_output=True, text=True, timeout=4)
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                    self.assertIn('PASS ' + mode + ' real SDL', run.stderr)
                    if mode == 'control': self.assertIn('status=accounted', run.stderr)
                    if mode == 'concurrent': self.assertIn('status=local-or-wheel-input', run.stderr)


class OptionalDependencies(unittest.TestCase):
    def test_missing_pkg_config_is_unmeasured(self):
        with mock.patch('test_input_phase.shutil.which', return_value=None), \
                mock.patch('subprocess.run') as run:
            with self.assertRaisesRegex(unittest.SkipTest, 'UNMEASURED: pkg-config not available'):
                RealSDL('test_marker_local_watcher_and_controls').test_marker_local_watcher_and_controls()
            run.assert_not_called()

    def test_missing_metadata_is_unmeasured(self):
        with mock.patch('test_input_phase.shutil.which', return_value='/fixture/pkg-config'), \
                mock.patch('subprocess.run', return_value=subprocess.CompletedProcess(
                    [], 1, '', "Package 'sdl3' not found")) as run:
            with self.assertRaisesRegex(unittest.SkipTest, 'UNMEASURED:.*sdl3'):
                RealSDL('test_marker_local_watcher_and_controls').test_marker_local_watcher_and_controls()
            run.assert_called_once_with(
                ['/fixture/pkg-config', '--cflags', '--libs', 'sdl3'],
                capture_output=True, text=True, timeout=120)

    def test_compile_failure_remains_failure(self):
        with mock.patch('test_input_phase.shutil.which', return_value='/fixture/pkg-config'), \
                mock.patch('subprocess.run', side_effect=[
                    subprocess.CompletedProcess([], 0, '-I/fixture/include', ''),
                    subprocess.CompletedProcess([], 1, '', 'fixture compile failure')]) as run:
            with self.assertRaisesRegex(AssertionError, 'fixture compile failure'):
                RealSDL('test_marker_local_watcher_and_controls').test_marker_local_watcher_and_controls()
            self.assertEqual(run.call_count, 2)
            self.assertEqual(run.call_args.args[0][0], 'c++')
            self.assertIn('-I/fixture/include', run.call_args.args[0])


if __name__ == '__main__':
    unittest.main()
