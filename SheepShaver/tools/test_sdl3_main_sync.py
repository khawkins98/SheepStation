"""Exercise the actual production sync function, with a stub SDL queue and real threads."""

import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / 'shared/SDL/video_sdl3.cpp'
FIXTURE = ROOT / 'SheepShaver/tools/sdl3_main_sync_fixture.cpp'


class SDL3MainSyncTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        subprocess.run([str(ROOT / 'SheepShaver/tools/ns-measurement-lease.sh'), 'wait'],
                       check=True, timeout=30)
        source = SOURCE.read_text()
        start = source.index('template <typename Fn>\nstatic bool run_sdl_main_sync(Fn &&fn)\n{')
        cls.body = source[start:source.index('\n}', start) + 2]
        cls.directory = tempfile.TemporaryDirectory(prefix='sdl3-main-sync-')
        cls.addClassCleanup(cls.directory.cleanup)
        cls.binary = cls.compile_body(cls.body, 'production')

    @classmethod
    def compile_body(cls, body, name):
        cpp = Path(cls.directory.name) / f'{name}.cpp'
        binary = Path(cls.directory.name) / name
        cpp.write_text(FIXTURE.read_text().replace('@PRODUCTION@', body))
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


if __name__ == '__main__':
    unittest.main()
