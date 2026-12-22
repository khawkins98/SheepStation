"""Exercise the actual production sync function, with a stub SDL queue and real threads."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / 'SheepShaver/src/SDL/video_sdl3.cpp'
FIXTURE = ROOT / 'SheepShaver/tools/tests/sdl3_main_sync_fixture.cpp'


class SDL3MainSyncTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        source = SOURCE.read_text()
        start = source.index('static std::atomic<uint64_t> g_sdl_main_sync_inactive_refusals{0};')
        fn_start = source.index('template <typename Fn>\nstatic bool run_sdl_main_sync(Fn &&fn)\n{', start)
        cls.body = source[start:source.index('\n}', fn_start) + 2]
        cls.directory = tempfile.TemporaryDirectory(prefix='sdl3-main-sync-')
        cls.addClassCleanup(cls.directory.cleanup)
        cls.binary = cls.compile_body(cls.body, 'production')

    @classmethod
    def compile_body(cls, body, name, fixture=FIXTURE):
        cpp = Path(cls.directory.name) / f'{name}.cpp'
        binary = Path(cls.directory.name) / name
        cpp.write_text(fixture.read_text().replace('@PRODUCTION@', body))
        result = subprocess.run(
            ['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread',
             '-fsanitize=address', '-fno-omit-frame-pointer', str(cpp), '-o', str(binary)],
            capture_output=True, text=True, timeout=120)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        return binary

    def run_case(self, binary, mode):
        env = dict(os.environ, ASAN_OPTIONS='detect_stack_use_after_return=1')
        return subprocess.run([str(binary), mode], env=env,
                              capture_output=True, text=True, timeout=15)

    def test_owner_startup_worker_refusal_queue_success_and_late_cancel(self):
        for mode in ('main-inactive', 'main-active', 'worker-inactive',
                     'queue-failure', 'queued-main', 'late-cancel'):
            with self.subTest(mode=mode):
                result = self.run_case(self.binary, mode)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertIn(f'PASS {mode}', result.stdout)

    def test_unsafe_inline_before_loop_is_rejected(self):
        mutant = self.body.replace('if (SDL_IsMainThread()) {',
                                   'if (SDL_IsMainThread() || !SDLVideoMainLoopActive()) {', 1)
        self.assertNotEqual(mutant, self.body)
        result = self.run_case(self.compile_body(mutant, 'unsafe-inactive'), 'worker-inactive')
        self.assertNotEqual(result.returncode, 0, 'worker unexpectedly ran inline safely')
        self.assertIn('SDL_IsMainThread()', result.stderr)

    def test_unsafe_inline_after_queue_failure_is_rejected(self):
        mutant = self.body.replace('\t\treturn false;\n\t}\n\tSDLVideoWakeMainLoop();',
                                   '\t\tfn();\n\t\treturn true;\n\t}\n\tSDLVideoWakeMainLoop();', 1)
        self.assertNotEqual(mutant, self.body)
        result = self.run_case(self.compile_body(mutant, 'unsafe-queue'), 'queue-failure')
        self.assertNotEqual(result.returncode, 0, 'worker unexpectedly ran inline safely')
        self.assertIn('SDL_IsMainThread()', result.stderr)

    def test_touching_expired_callable_after_cancel_is_rejected(self):
        mutant = self.body.replace('if (!s->cancelled)', 'if (true)', 1)
        self.assertNotEqual(mutant, self.body)
        result = self.run_case(self.compile_body(mutant, 'unsafe-cancel'), 'late-cancel')
        self.assertNotEqual(result.returncode, 0, 'late callback touched an expired callable')
        self.assertTrue('AddressSanitizer' in result.stderr or 'live_tokens' in result.stderr,
                        result.stdout + result.stderr)

    def test_inactive_worker_refusal_log_is_rate_limited(self):
        driver = FIXTURE.read_text().split('int main(', 1)[0] + r'''
int main() {
    active = false;
    std::thread w1([] {
        for (int i = 0; i < 10; ++i) {
            assert(!run_sdl_main_sync([] { ++fn_calls; }));
            assert(!run_sdl_main_sync([] { fn_calls += 2; }));
        }
    });
    w1.join();
    assert(fn_calls == 0 && queue_calls == 0);
    active = true;
    std::thread w2([] {
        assert(run_sdl_main_sync([] { assert(SDL_IsMainThread()); ++fn_calls; }));
    });
    consume_on_main();
    w2.join();
    assert(fn_calls == 1 && queue_calls == 1);
    active = false;
    std::thread w3([] {
        for (int i = 0; i < 5; ++i) {
            assert(!run_sdl_main_sync([] { ++fn_calls; }));
        }
    });
    w3.join();
    assert(fn_calls == 1);
    printf("PASS rate-limit\n");
}
'''
        cpp = Path(self.directory.name) / 'rate_limit.cpp'
        binary = Path(self.directory.name) / 'rate_limit'
        cpp.write_text(driver.replace('@PRODUCTION@', self.body))
        build = subprocess.run(
            ['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pthread',
             '-fsanitize=address', '-fno-omit-frame-pointer', str(cpp), '-o', str(binary)],
            capture_output=True, text=True, timeout=120)
        self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
        result = subprocess.run([str(binary)], capture_output=True, text=True, timeout=15)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('PASS rate-limit', result.stdout)
        self.assertEqual(
            result.stderr.count('[VIDEO] main-thread call refused: SDL main loop inactive on worker'),
            2,
            result.stderr,
        )
        self.assertIn('19 additional inactive worker call(s) refused', result.stderr)


    def test_paired_refresh_wake_preserves_queue_ownership(self):
        source = SOURCE.read_text()
        start = source.index('static void enable_refresh_driven_present()\n{')
        end = source.index('\nvoid update_sdl_video(', start)
        binary = self.compile_body(source[start:end], 'refresh',
                                   FIXTURE.with_name('sdl3_refresh_present_fixture.cpp'))
        # Each process latches its launch configuration once.
        cases = (
            # (NS_UNCLASSIC_DIR, NS_UNCLASSIC_PAIR, NS_UNCLASSIC_SOCKET, expected)
            (None, None, None, 0),
            (None, 'relative', None, 0),
            (None, '/paired', '/conflict', 0),
            (None, '/paired', None, 1),
            ('/dir', None, None, 1),
            ('relative', None, None, 0),
            ('/dir', None, '/conflict', 0),
            ('/dir', 'relative', None, 1),
            ('relative', '/paired', None, 0),
            ('', '/paired', None, 1),
            ('/dir', '/paired', '/conflict', 0),
        )
        for uc_dir, pair, socket, expected in cases:
            with self.subTest(uc_dir=uc_dir, pair=pair, socket=socket):
                env = os.environ.copy()
                for key, value in (('NS_UNCLASSIC_DIR', uc_dir),
                                   ('NS_UNCLASSIC_PAIR', pair),
                                   ('NS_UNCLASSIC_SOCKET', socket)):
                    env.pop(key, None)
                    if value is not None:
                        env[key] = value
                subprocess.run([binary, str(expected)], env=env, check=True, timeout=15)


if __name__ == '__main__':
    unittest.main()
