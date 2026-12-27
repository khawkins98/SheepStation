# `ApiCompatGLProbe`: portable Mac OS 9 OpenGL API compatibility probe

Issue [#205](https://github.com/khawkins98/NewSheep/issues/205) Section 9A OpenGL compatibility
pilot (`gl-offscreen-compat-v1`). It extends the portable API compatibility suite in
[`SheepShaver/tools/api-compat/`](../api-compat/README.md) to compare stock Apple Software OpenGL
(`sheepstation-guest-fallback`), SheepStation Hosted OpenGL Preview (`sheepstation-accelerated`),
and physical PowerPC Mac OS 9.2.2 hardware (`hardware-ppc-922`, currently `UNMEASURED`).

## Portability contract

The **same PEF binary** must run unmodified on physical PowerPC Mac OS 9.2.2 hardware and inside
SheepStation. To keep that true, `api_compat_gl_probe.c`:

- uses only documented Mac OS 9 Toolbox, File Manager, Gestalt, Process Manager, Code Fragment
  Manager, Name Registry (`NameRegistryLib`), and public `OpenGLLibrary` AGL/GL calls;
- includes nothing from `guest-tools-launcher/` or the testbench headers;
- reads no SheepStation low-memory signature (`0x2860`/`0x2864`);
- executes no emulator opcode (`0xFExx`) and contains no inline assembly.

`SheepShaver/tools/tests/test_api_compat_gl.py` enforces this with a static source audit, positive
controls proving planted tokens are caught, and a binary check verifying the PEF data fork contains
no testbench EmulOp stub.

## What it tests

The probe dynamically resolves public `OpenGLLibrary` TVectors, creates a 64x64 double-buffered
AGL window drawable (`aglSetDrawable` on a plain 64x64 `NewCWindow` with cursor hidden and
readback via `CopyBits` into a sentinel-guarded 32-bit `GWorld`, which works unmodified on both
Apple Software OpenGL and Hosted OpenGL Preview), and runs six deterministic checks chosen to avoid
subpixel or GPU rounding ambiguity:

1. **`clear_scissor`**: blue full clear `(0, 0, 255)` followed by an integer-aligned red scissor
   clear `(255, 0, 0)` over `[16..48) x [16..48)`.
2. **`ortho_quads`**: orthographic `glOrtho(0, 64, 0, 64, -1, 1)` flat-shaded integer-aligned solid
   red, green, and cyan `GL_QUADS` over a black clear.
3. **`clipped_triangles`**: magenta full clear with an oversized yellow square rendered as two
   flat-shaded `GL_TRIANGLES` clipped by an integer-aligned scissor box `[20..44) x [20..44)`.
4. **`readpixels_rgba`**: `glReadPixels(24, 24, 16, 16, GL_RGBA, GL_UNSIGNED_BYTE, ...)` into a
   sentinel-filled buffer with a 64-byte tail guard before `aglSwapBuffers`.
5. **`readpixels_bgra`**: `glReadPixels(24, 24, 16, 16, GL_BGRA_EXT, GL_UNSIGNED_BYTE, ...)` into a
   sentinel-filled buffer with a 64-byte tail guard before `aglSwapBuffers`.
6. **`gl_errors`**: `glGetError()` after valid calls (`GL_NO_ERROR = 0x0000`) and after intentional
   invalid-enum (`glBindTexture(0xDEAD, 0)` -> `GL_INVALID_ENUM = 0x0500`) and invalid-value
   (`glViewport(0, 0, -1, 64)`, `glScissor(0, 0, 64, -1)`, `glGenTextures(-1, ...)`:
   `GL_INVALID_VALUE = 0x0501`) calls, verifying error draining back to `0x0000`.

### Renderer identity separation

`GL_VENDOR`, `GL_RENDERER`, `GL_VERSION`, `GL_EXTENSIONS`, AGL version, and `AGL_ACCELERATED` are
recorded under `renderer.*` as renderer identity metadata. They are checked for non-empty presence
and within-profile repeatability (`check-repeats`), and are strictly excluded from cross-profile
portable comparisons (`sheepstation-guest-fallback` vs `sheepstation-accelerated` vs
`hardware-ppc-922`) so Apple Software Renderer and Hosted OpenGL compare cleanly on portable pixel
digests and error state.

## Build

From `SheepShaver/`, with the pinned Retro68 image:

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p build/api-compat-gl-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/api-compat-gl-probe:/src:ro" \
  -v "$PWD/build/api-compat-gl-probe:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```

The output is `build/api-compat-gl-probe/ApiCompatGLProbe.bin` (MacBinary, never committed).
