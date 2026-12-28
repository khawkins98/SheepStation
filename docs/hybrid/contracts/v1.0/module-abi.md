# Hybrid Applications Contract v1.0: Generic WebAssembly Module ABI

**Status:** Frozen stable contract (`1.0`, no legacy shims) | **Date:** 2026-12-27
**Scope:** Application-agnostic export table, import prohibition, bounded linear memory (`max_pages`) contract, optional viewport tile-render export (`0x0001`), and optional bidirectional streaming exports (`0x0002`) for embedded WebAssembly engines.

**Backward-compatibility guarantee:** Hybrid `1.0` is a frozen stable contract. Minor revisions (`1.x`) may only introduce backwards-compatible optional feature bits; all core `1.0` exports, signatures, and `sh_abi_version() == 0x00010000` remain stable across `1.x`. Pre-release `0.1..0.4` modules are rejected with `HYBRID_ERR_BAD_VERSION`.

See also: [Package format (`1.0`)](package-format.md) and [Guest protocol (`1.0`)](guest-protocol.md).
Constants mirror [`SheepShaver/src/include/hybrid_abi.h`](../../../../SheepShaver/src/include/hybrid_abi.h).

## 1. Module Requirements

Every `1.0` WebAssembly module must satisfy all structural constraints before instantiation:
- Valid WebAssembly binary magic (`\0asm`) and version `1` (`01 00 00 00`).
- **Zero imports:** Either no import section (section ID `2`), or an import section declaring count `0`. Arbitrary host imports are rejected.
- **No `start` section:** Section ID `8` is forbidden so instantiation cannot run unbudgeted top-level code.
- **Exported bounded linear memory:** Export name `"memory"` with export kind `0x02` (memory), referencing a memory declaration with an **explicit `max_pages` limit** (limits flag `0x01`, `max_pages >= min_pages`, `max_pages > 0`). Unbounded memory declarations (limits flag `0x00`) are rejected.

## 2. Fixed Core Export Table (`1.0`)

The generic worker validates this exact static export set instead of reflecting over application-specific names:

| Export name | Kind | Signature | Contract |
| --- | --- | --- | --- |
| `memory` | memory | linear memory (`min`, explicit `max`) | Exported bounded linear memory for host-module buffer exchange |
| `sh_abi_version` | func | `() -> i32` | Must return `0x00010000` (`(1 << 16) \| 0`) for ABI `1.0`; no legacy shims |
| `sh_alloc` | func | `(len: i32) -> i32` | Allocate `len` bytes in linear memory; return offset (`> 0`) or `0` on failure |
| `sh_free` | func | `(ptr: i32, len: i32) -> ()` | Release a region previously returned by `sh_alloc` |
| `sh_dispatch` | func | `(handle: i32, op: i32, req_ptr: i32, req_len: i32, resp_ptr: i32, resp_cap: i32) -> i32` | Execute an opaque app-defined command over bounded buffers; return bytes written (`>= 0`) or negative error code |
| `sh_close` | func | `(handle: i32) -> i32` | Close an open session/document handle and release state |

### Optional Export: `HYBRID_FEAT_VIEWPORT_TILES` (`optional_features & 0x0001`)

| Export name | Kind | Signature | Contract |
| --- | --- | --- | --- |
| `sh_render_tile` | func | `(handle: i32, x: i32, y: i32, w: i32, h: i32, out_ptr: i32, out_cap: i32) -> i32` | Render a tightly packed straight-alpha sRGB `RGBA8` tile (`w * h * 4` bytes) into `out_ptr..out_ptr+out_cap` |

### Optional Exports: `HYBRID_FEAT_STREAMS` (`optional_features & 0x0002`)

Both exports are required when bit `0x0002` is set, and both are forbidden when bit `0x0002` is clear:

| Export name | Kind | Signature | Contract |
| --- | --- | --- | --- |
| `sh_stream_commit` | func | `(handle: i32, kind: i32, meta_ptr: i32, meta_len: i32, data_ptr: i32, data_len: i32, resp_ptr: i32, resp_cap: i32) -> i32` | Consume a committed upload stream (`meta_ptr..meta_ptr+meta_len` and `data_ptr..data_ptr+data_len`); write up to `resp_cap` bytes to `resp_ptr` and return byte count (`>= 0`) or negative error code |
| `sh_stream_export` | func | `(handle: i32, kind: i32, meta_ptr: i32, meta_len: i32, out_len_ptr: i32) -> i32` | Produce a download stream buffer allocated in linear memory; write little-endian `u32` byte length to `*out_len_ptr` and return `data_ptr > 0` or negative error code. The worker copies the bytes, computes SHA-256, and immediately calls `sh_free(data_ptr, out_len)` |

### Exact Export Count by `optional_features`

| `optional_features` | Export count | Export set |
| --- | --- | --- |
| `0x0000` | `6` | `memory`, `sh_abi_version`, `sh_alloc`, `sh_free`, `sh_dispatch`, `sh_close` |
| `0x0001` | `7` | core 6 + `sh_render_tile` |
| `0x0002` | `8` | core 6 + `sh_stream_commit`, `sh_stream_export` |
| `0x0003` | `9` | core 6 + `sh_render_tile`, `sh_stream_commit`, `sh_stream_export` |

Any unknown `optional_features` bit (`& ~0x0003`) is rejected pre-execution in both broker manifest validation and worker `INIT`.

## 3. Buffer and Pixel Format Rules

- On macOS JavaScriptCore, `WebAssembly.Memory.buffer` may detach and move on `memory.grow`; the worker wraps it in a transient `Uint8Array` and re-fetches it after every Wasm call (including every `sh_alloc`).
- Viewport tile dimensions on `RENDER_TILE` (`0x000E`) are bounded to `1..256` width and `1..256` height (`262144` bytes maximum per tile, stride `w * 4`).
- Color encoding is straight-alpha sRGB `RGBA8` (`R, G, B, A` bytes in order).
- Application operation codes and stream `kind` values remain private between the PowerPC UI and its embedded module; the host runtime must never branch on app names, creator codes, or command numbers.
- The broker treats every return value, offset, and byte count from the worker as untrusted and validates bounds before copying bytes to guest memory or committing pixels.

## 4. Conformance Fixtures

Deterministic `.wasm` fixtures live under [`SheepShaver/tools/hybrid/fixtures/v1.0/module/`](../../../../SheepShaver/tools/hybrid/fixtures/v1.0/module/) and are indexed with SHA-256 digests in `contracts_v1_0.json`.
They cover valid bounded modules for all four feature masks (`0`, `1`, `2`, `3`) and invalid modules (unbounded memory missing `max_pages`, `max_pages < min_pages`, has import, has `start` section, missing export, missing `"memory"`, wrong ABI version `0.4`, wrong `sh_stream_commit` signature, wrong `sh_stream_export` signature, missing `sh_stream_export`, bad magic).
They are validated offline by `SheepShaver/tools/tests/test_hybrid_contracts_v10.py`.
