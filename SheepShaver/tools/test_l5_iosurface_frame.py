"""L5 CVPixelBufferRef / IOSurface Metal frame buffer contract and runtime tests."""

import importlib.util
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
UTILS_H = ROOT / 'SheepShaver/src/MacOSX/utils_macosx.h'
UTILS_MM = ROOT / 'SheepShaver/src/MacOSX/utils_macosx.mm'
VIDEO_SDL3 = ROOT / 'SheepShaver/src/SDL/video_sdl3.cpp'
CONFIGURE_AC = ROOT / 'SheepShaver/src/Unix/configure.ac'

spec = importlib.util.spec_from_file_location('env_inventory', ROOT / 'tools/env_inventory.py')
ei = importlib.util.module_from_spec(spec)
spec.loader.exec_module(ei)

HARNESS_MM = r'''
#include <SDL3/SDL.h>
#include <CoreVideo/CoreVideo.h>
#include <Foundation/Foundation.h>
#include <cassert>
#include <cstdio>

void *ns_frame_buffer_create_osx(int width, int height);
void *ns_frame_buffer_lock_osx(void *buffer, int *pitch);
void ns_frame_buffer_unlock_osx(void *buffer);
void ns_frame_buffer_release_osx(void *buffer);

@PRODUCTION@

static SDL_Texture *wrap_pixelbuffer(SDL_Renderer *ren, void *pb, int w, int h) {
    SDL_PropertiesID props = SDL_CreateProperties();
    assert(props != 0);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_ARGB8888);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, w);
    SDL_SetNumberProperty(props, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, h);
    SDL_SetPointerProperty(props, SDL_PROP_TEXTURE_CREATE_METAL_PIXELBUFFER_POINTER, pb);
    SDL_Texture *tex = SDL_CreateTextureWithProperties(ren, props);
    SDL_DestroyProperties(props);
    return tex;
}

int main() {
    assert(ns_frame_buffer_create_osx(0, 16) == nullptr);
    assert(ns_frame_buffer_create_osx(16, -1) == nullptr);
    int null_pitch = 123;
    assert(ns_frame_buffer_lock_osx(nullptr, &null_pitch) == nullptr);
    assert(null_pitch == 0);
    ns_frame_buffer_unlock_osx(nullptr);
    ns_frame_buffer_release_osx(nullptr);

    assert(SDL_Init(SDL_INIT_VIDEO));
    SDL_Window *win = SDL_CreateWindow("l5-test", 16, 16, SDL_WINDOW_HIDDEN | SDL_WINDOW_METAL);
    assert(win != nullptr);
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, "metal");
    SDL_Renderer *ren = SDL_CreateRenderer(win, nullptr);
    assert(ren != nullptr);
    const char *rname = SDL_GetRendererName(ren);
    assert(rname != nullptr && SDL_strcasecmp(rname, "metal") == 0);

    void *bufs[2] = {
        ns_frame_buffer_create_osx(16, 16),
        ns_frame_buffer_create_osx(16, 16),
    };
    assert(bufs[0] != nullptr && bufs[1] != nullptr);
    assert(bufs[0] != bufs[1]);

    SDL_Texture *texs[2] = {
        wrap_pixelbuffer(ren, bufs[0], 16, 16),
        wrap_pixelbuffer(ren, bufs[1], 16, 16),
    };
    assert(texs[0] != nullptr && texs[1] != nullptr);

    const uint32_t colors[2] = {0xFF112233u, 0xFF445566u};
    for (int i = 0; i < 2; ++i) {
        int pitch = 0;
        void *base = ns_frame_buffer_lock_osx(bufs[i], &pitch);
        assert(base != nullptr);
        assert(pitch >= 16 * 4);
        for (int y = 0; y < 16; ++y) {
            uint32_t *row = (uint32_t *)((uint8_t *)base + y * pitch);
            for (int x = 0; x < 16; ++x) {
                row[x] = colors[i];
            }
        }
        ns_frame_buffer_unlock_osx(bufs[i]);

        SDL_SetTextureBlendMode(texs[i], SDL_BLENDMODE_NONE);
        SDL_SetRenderDrawColor(ren, 0, 0, 0, 0);
        SDL_RenderClear(ren);
        assert(SDL_RenderTexture(ren, texs[i], nullptr, nullptr));
        SDL_Surface *readback = SDL_RenderReadPixels(ren, nullptr);
        assert(readback != nullptr);
        const uint32_t got = *(const uint32_t *)readback->pixels;
        SDL_DestroySurface(readback);
        assert(got == colors[i]);
    }

    for (int i = 0; i < 2; ++i) {
        SDL_DestroyTexture(texs[i]);
        ns_frame_buffer_release_osx(bufs[i]);
    }
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    printf("PASS l5_metal_double_buffer\n");
    return 0;
}
'''


def _extract_frame_buffer_helpers(mm_text: str) -> str:
    start = mm_text.index('void *ns_frame_buffer_create_osx(int width, int height)')
    end_marker = 'void ns_frame_buffer_release_osx(void *buffer)'
    end_pos = mm_text.index(end_marker, start)
    close_brace = mm_text.index('\n}', end_pos) + 2
    return mm_text[start:close_brace]


class L5IOSurfaceFrameTest(unittest.TestCase):
    def test_configure_checks_corevideo_framework(self):
        cfg = CONFIGURE_AC.read_text(encoding='utf8')
        self.assertRegex(cfg, r'AC_CHECK_FRAMEWORK\(\s*CoreVideo\b')

    def test_utils_macosx_declares_and_guards_helpers(self):
        hdr = UTILS_H.read_text(encoding='utf8')
        mm = UTILS_MM.read_text(encoding='utf8')
        for sym in (
            'ns_frame_buffer_create_osx',
            'ns_frame_buffer_lock_osx',
            'ns_frame_buffer_unlock_osx',
            'ns_frame_buffer_release_osx',
        ):
            self.assertIn(sym, hdr)
            self.assertIn(sym, mm)
        self.assertIn('ibraud/SheepRazor', mm)
        self.assertIn('GPL-2.0-or-later', mm)
        # Must remain guarded under SDL 3.0.0+ so SDL2 link gates keep compiling cleanly.
        sdl3_idx = hdr.index('SDL_VERSION_ATLEAST(3,0,0)')
        self.assertGreater(hdr.index('ns_frame_buffer_create_osx'), sdl3_idx)

    def test_instruments_catalogued_and_video_sdl3_contract(self):
        rows = {row['name']: row for row in ei.load_records(ROOT)}
        self.assertIn('NS_SDL3_IOSURFACE_FRAME', rows)
        self.assertIn('NS_L5_FRAME_METRICS', rows)
        src = VIDEO_SDL3.read_text(encoding='utf8')
        self.assertIn('getenv("NS_SDL3_IOSURFACE_FRAME")', src)
        self.assertIn('getenv("NS_L5_FRAME_METRICS")', src)
        self.assertIn('SDL_PROP_TEXTURE_CREATE_METAL_PIXELBUFFER_POINTER', src)
        self.assertIn('[L5-FRAME-MODE]', src)
        self.assertIn('[L5-FRAME-METRICS]', src)
        self.assertIn('TASK_EVENTS_INFO', src)

    @unittest.skipUnless(sys.platform == 'darwin', 'CoreVideo/Metal runtime test is macOS-only')
    def test_corevideo_double_buffer_metal_roundtrip(self):
        mm_text = UTILS_MM.read_text(encoding='utf8')
        body = _extract_frame_buffer_helpers(mm_text)
        sdl_flags = ['-I/opt/homebrew/include', '-L/opt/homebrew/lib', '-Wl,-rpath,/opt/homebrew/lib', '-lSDL3']
        pkg_config = shutil.which('pkg-config')
        if pkg_config:
            pc = subprocess.run(
                [pkg_config, '--cflags', '--libs', 'sdl3'],
                capture_output=True, text=True, timeout=15, check=False,
            )
            if pc.returncode == 0 and pc.stdout.strip():
                sdl_flags = shlex.split(pc.stdout)
                for tok in list(sdl_flags):
                    if tok.startswith('-L'):
                        sdl_flags.append(f'-Wl,-rpath,{tok[2:]}')
        with tempfile.TemporaryDirectory(prefix='l5-pb-test-') as tmpdir:
            src_mm = Path(tmpdir) / 'l5_test.mm'
            binary = Path(tmpdir) / 'l5_test'
            src_mm.write_text(HARNESS_MM.replace('@PRODUCTION@', body), encoding='utf8')
            build = subprocess.run(
                [
                    'clang++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                    *sdl_flags,
                    '-framework', 'CoreVideo', '-framework', 'Foundation',
                    str(src_mm), '-o', str(binary),
                ],
                capture_output=True, text=True, timeout=60,
            )
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=30)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn('PASS l5_metal_double_buffer', run.stdout)


if __name__ == '__main__':
    unittest.main()
