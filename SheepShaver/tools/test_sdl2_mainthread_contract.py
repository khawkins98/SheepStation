#!/usr/bin/env python3
"""Pin SDL2's process-main-thread window path (#1221).

SDL2 has no SDL_RunOnMainThread. SheepShaver's normal SDL2 lifecycle already
runs on the process main thread, so dispatching that work back to GCD and
waiting synchronously deadlocks the only consumer of dispatch_get_main_queue().
This is source-contract coverage: it verifies the branch that prevents that
self-deadlock; the SDL2 link gate and Finder journey cover the real window.
"""

import unittest
from pathlib import Path
import subprocess
import sys
import tempfile


SOURCE = Path(__file__).resolve().parents[2] / "shared/SDL/video_sdl2.cpp"
FIXTURE = Path(__file__).resolve().parents[2] / "shared/SDL/sdl2_mainthread_test.cpp"


def assert_inline_create_contract(source: str) -> None:
    helper = source.index("static SDL_Window *create_sdl_window_on_main")
    inline = source.index("if (sdl2_on_process_main_thread())", helper)
    create = source.index("return SDL_CreateWindow(", inline)
    queued = source.index("dispatch_async(dispatch_get_main_queue()", helper)
    if not inline < create < queued:
        raise AssertionError("the main-thread create path queues before returning inline")


class SDL2MainThreadContractCase(unittest.TestCase):
    def setUp(self):
        self.source = SOURCE.read_text(encoding="utf-8")

    def test_create_is_inline_on_the_process_main_thread(self):
        assert_inline_create_contract(self.source)

    def test_destroy_is_inline_on_the_process_main_thread(self):
        helper = self.source.index("static void delete_sdl_video_window")
        inline = self.source.index("if (sdl2_on_process_main_thread())", helper)
        destroy = self.source.index("SDL_DestroyWindow(orphan_window)", inline)
        fallback = self.source.index("destroy_sdl_window_and_renderer_on_main", inline)
        self.assertLess(inline, destroy)
        self.assertLess(destroy, fallback,
                        "normal teardown must not depend on a GCD main-queue drain")

    def test_worker_dispatch_is_explicitly_a_fallback(self):
        self.assertIn('#include "sdl2_mainthread.h"', self.source)
        self.assertIn("guarded compatibility fallback", self.source)

    @unittest.skipUnless(sys.platform == "darwin", "pthread_main_np is Darwin-only")
    def test_production_predicate_distinguishes_main_from_worker(self):
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "sdl2_mainthread_test"
            subprocess.run([
                "c++", "-std=c++17", "-Wall", "-I", str(FIXTURE.parent),
                "-o", str(binary), str(FIXTURE),
            ], check=True, timeout=120)
            completed = subprocess.run([str(binary)], capture_output=True, text=True, check=True, timeout=30)
        self.assertIn("main=inline worker=dispatch", completed.stdout)

    def test_removing_the_inline_guard_kills_this_contract(self):
        mutant = self.source.replace(
            "if (sdl2_on_process_main_thread())\n\t\treturn SDL_CreateWindow(",
            "if (false)\n\t\treturn SDL_CreateWindow(", 1)
        with self.assertRaises(ValueError):
            assert_inline_create_contract(mutant)


if __name__ == "__main__":
    unittest.main()
