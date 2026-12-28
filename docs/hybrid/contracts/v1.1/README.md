# Hybrid Applications Contract v1.1 (Additive Extensions)

This document specifies the additive Hybrid `1.1` extensions built on top of the frozen [Hybrid 1.0 contracts](../v1.0/guest-protocol.md). All `1.0` contracts, fixtures, Gestalt invariants, package layouts, and opcodes (`0x0001..0x000E`) remain unchanged and supported.

## 1. Protocol and Gestalt Negotiation

- `NS_HYBRID_PROTO_MAJOR = 1`, `NS_HYBRID_PROTO_V11_MINOR = 1`
- `NS_HYBRID_MODULE_ABI_V11_VERSION = 0x00010001` (workers also accept `0x00010000`)
- Capability bits added to `'ShHc'` and `HELLO` `D0`:
  - `HYBRID_CAP_SHM_SURFACE = 0x0010`
  - `HYBRID_CAP_DIAG_ERR = 0x0020`
  - `HYBRID_CAPS_V11 = 0x003F`
- Gestalt triplet advertised when Hybrid is enabled:
  - `'ShHb'` = `0x53480101`
  - `'ShHc'` = `0x4859003F`
  - `'ShHk'` = `0x53480101 ^ 0x4859003F ^ 0x53684862` = `0x4879495C`
- Envelope version handling on `OP_DEBUG_STR` (`0xfe67`):
  - `major == 1 && minor <= 1` accepted; `0.x`, `1.2+`, and `2.0+` return `HYBRID_ERR_BAD_VERSION`.
  - Opcodes `0x000F..0x0012` require `proto_minor >= 1`; sending them in a `1.0` envelope returns `HYBRID_ERR_BAD_VERSION`.

## 2. Additive Opcodes (`0x000F..0x0012`)

All inline payload fields are big-endian.

| Opcode | Name | Payload (bytes) | Header fields | Reply registers |
| --- | --- | --- | --- | --- |
| `0x000F` | `SURFACE_OPEN` | `8`: `width:u32`, `height:u32` (clamped to `16..1600` x `16..1200`) | `session_id`, `session_gen` | `d0=OK`, `d1=surface_gen`, `d2=width`, `d3=height` |
| `0x0010` | `SURFACE_RENDER` | `12`: `arg0:i32`, `arg1:i32`, `ts_ms:u32` | `session_id`, `session_gen`, `viewport_gen=surface_gen`, `request_id`, `doc_handle` | `d0=OK`, `d1=req_id`, `d2=surface_gen`, `d3=coalesced(0/1)` |
| `0x0011` | `SURFACE_ACQUIRE` | `16`: `dst_addr:u32`, `dst_rowbytes:u32`, `packed_wh:u32`, `last_seq:u32` | `session_id`, `session_gen`, `viewport_gen=surface_gen` | `d0=OK`, `d1=seq`, `d2=(copy_w<<16)\|copy_h` (or `0`), `d3=updated(0/1)` |
| `0x0012` | `GET_LAST_ERROR` | `8`: `out_addr:u32`, `out_cap:u32` (clamped `<= 256`) | `session_id`, `session_gen` | `d0=OK`, `d1=bytes_written`, `d2=last_err_code`, `d3=0` |

### `SURFACE_OPEN` (`0x000F`)

- The broker allocates an immediate-unlink double-buffered `HostShmSurface` (`magic = 0x53485346` `'SHSF'`, compact SHM name `"/sh%x-%x-%x"`, `FD_CLOEXEC`).
- The SHM file descriptor is transferred to the Seatbelt-sandboxed worker via `SCM_RIGHTS` (`MSG_CMSG_CLOEXEC` + `FD_CLOEXEC`).
- The worker validates the FD with `ns_shm_validate_fd(..., 1600, 1200, claimed_size)`, maps it `PROT_READ | PROT_WRITE, MAP_SHARED`, checks header invariants, and immediately closes the received FD. No filesystem path is opened by the worker.
- Both sides unmap prior mappings cleanly on replace, close, or teardown.

### `SURFACE_RENDER` (`0x0010`)

- Requires `surface_gen == s->surface_gen`; stale generations return `HYBRID_ERR_STALE_SESSION`.
- Uses latest-frame coalescing: if a pending `SurfaceRender` for the same `surface_gen` is already queued, its `(arg0, arg1, ts_ms)` and `req_id` are replaced in place (`d3 = 1`).
- Worker calls Wasm export `sh_render_surface(doc_handle, width, height, arg0, arg1, ts_ms) -> i32`:
  - `< 0`: records diagnostic error, returns `HYBRID_WMSG_RSP_ERR`.
  - `== 0`: no-op; no frame published.
  - `> 0`: treated as linear-memory `u32` pointer to `width * height * 4` RGBA8 bytes. Bounds are checked with 64-bit arithmetic, pixels are copied into the inactive buffer slot (`1 - active_idx`), and `active_idx` then `seq` (skipping `0` on wrap) are published with `__ATOMIC_RELEASE`.

### `SURFACE_ACQUIRE` (`0x0011`)

- Synchronous, zero-IPC fast path: never blocks on the session worker thread or `s->mu`.
- Reads `seq` with `__ATOMIC_ACQUIRE`. Returns `d3 = 0` immediately when `seq == 0 || seq == last_seq`.
- Reads `active_idx` with `__ATOMIC_ACQUIRE` (rejects `>= 2`). Uses broker-private geometry (`shm_w`, `shm_h`) rather than worker-writable header stride fields.
- Validates the guest destination buffer with `ns_host_guest_collect_write_chunks()` under the Hybrid `0x3000` LowMem guard and UnClassic peer-page isolation, then converts RGBA8 to BE ARGB32 via `ns_shm_scatter_rgba_to_beargb()` (ARM64 NEON `vqtbl1q_u8` with scalar fallback).

### `GET_LAST_ERROR` (`0x0012`)

- Writes the session's last sanitized diagnostic message (`<= 256` bytes; every byte `< 0x20` or `>= 0x7F` replaced with `' '`) into page-validated guest memory (`0x3000` LowMem + UnClassic peer-page isolation).
- Whenever a worker returns `HYBRID_WMSG_RSP_ERR`, the broker sanitizes and stores the detail and emits a rate-limited single-line `[HYBRID-ERR] session=%u op=0x%04x code=%u msg=%s` line to `stderr`. Worker `stdin`, `stdout`, and `stderr` remain bound to `/dev/null`.

## 3. Module ABI v1.1 and Benign Linker Exports

- Manifests with `format_major == 1 && format_minor == 1` allow feature bits `0x0007` (`HYBRID_FEAT_VIEWPORT_TILES | HYBRID_FEAT_STREAMS | NS_HYBRID_FEAT_SURFACE`) in `required_features` and `optional_features` and reject bits `>= 0x0008`.
- `format_minor == 0` manifests continue to require `required_features == 0` and `optional_features <= 0x0003`.
- Feature bit `NS_HYBRID_FEAT_SURFACE = (1 << 2)` (`0x0004`) requires the export `sh_render_surface` with exact signature `(i32, i32, i32, i32, i32, i32) -> i32`.
- Static validation permits only these three benign LLVM/lld linker exports, with exact export kind and valid section index:
  - `__data_end` (kind `0x03`, global)
  - `__heap_base` (kind `0x03`, global)
  - `__indirect_function_table` (kind `0x01`, table)
- All unknown exported functions, globals, tables, imports, `start` sections, multi-memory modules, and unbounded memories remain rejected.
