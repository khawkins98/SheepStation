# Hybrid Applications Contract v1.0: Guest-to-Broker Protocol

**Status:** Frozen stable contract (`1.0`, no legacy shims) | **Date:** 2026-12-27
**Scope:** Safe 3-selector Gestalt discovery gate, `OP_DEBUG_STR` (`0xfe67`) wire envelope, frozen opcodes `0x0001..0x000E` (verbatim from `0.4`), credit-paced bidirectional upload and download streaming, explicit `POLL` `D1/D2/D3` register contracts, unified `4096`-byte stream metadata cap, page-validated guest copies, error codes `1..19`, and runtime budgets.

**Backward-compatibility guarantee:** Hybrid `1.0` is a frozen stable contract. Minor revisions (`1.x`) preserve all `1.0` opcodes (`0x0001..0x000E`), wire header offsets, reply status/error codes (`1..19`), and `POLL` event contracts (`1..7`). Pre-release `0.1..0.4` envelopes are rejected with `HYBRID_ERR_BAD_VERSION`.

See also: [Package format (`1.0`)](package-format.md) and [Module ABI (`1.0`)](module-abi.md).
Constants mirror [`SheepShaver/src/include/hybrid_abi.h`](../../../../SheepShaver/src/include/hybrid_abi.h) and [`SheepShaver/src/include/hybrid_broker.h`](../../../../SheepShaver/src/include/hybrid_broker.h).

## 1. Opt-in Enablement

During release rollout, the host bridge is **default OFF**.
- Enabled via environment variable `NS_HYBRID=1` (`1`, `true`, `yes`, case-insensitive) or pref `hybrid true`.
- Explicit `NS_HYBRID=0` (`0`, `false`, `no`, case-insensitive) overrides the pref.
- Any unrecognized non-empty `NS_HYBRID` value fails closed (disabled).
- Never use PixelProof's private test opcode for discovery.
- Broker launch kill-switch: `NS_HYBRID_KILL_SWITCH=1` (or any unrecognized non-empty value) or JSON `"kill_switch": true` in the approval store (reloaded live on stat change) immediately blocks all new launches with `HYBRID_ERR_DISABLED`.

## 2. Three-Selector Gestalt Discovery Gate

When enabled, the host registers three Gestalt selectors via `_NewGestalt` (`$A3AD`) once `'sysv'` resolves, and resets/re-arms registration on every warm restart (`EmulOpResetGuestServices()`). Existing selectors are never overwritten so conflicts fail closed.

| Selector | FourCC (`u32`) | Returned value | Frozen `1.0` value |
| --- | --- | --- | --- |
| `'ShHb'` | `0x53684862` | `(0x5348 << 16) \| (proto_major << 8) \| proto_minor` | `0x53480100` |
| `'ShHc'` | `0x53684863` | `(0x4859 << 16) \| (cap_bits & 0xFFFF)` | `0x4859000F` |
| `'ShHk'` | `0x5368486B` | `v_ShHb ^ v_ShHc ^ 0x53684862` | `0x4879496D` |

Capability bits (low 16 bits of `'ShHc'`, low 15 bits of `HELLO` `D0`):
- `0x0001`: discovery (`HYBRID_CAP_DISCOVERY`)
- `0x0002`: package streaming (`HYBRID_CAP_PKG_STREAM`)
- `0x0004`: document streaming (`HYBRID_CAP_DOC_STREAM`)
- `0x0008`: viewport tiles (`HYBRID_CAP_VIEWPORT_TILES`)

### Mandatory Guest Pre-Check

Before ever invoking `OP_DEBUG_STR` (`0xfe67`), a guest client MUST query all three selectors and verify:
1. All three calls return `noErr` (`0`).
2. `(v_ShHb >> 16) == 0x5348` and `(v_ShHc >> 16) == 0x4859`.
3. `v_ShHk == (v_ShHb ^ v_ShHc ^ 0x53684862)`.

Any missing, partial, or conflicting selector immediately reports "Hybrid unavailable" with zero `0xfe67` invocation and zero trap.

## 3. Wire Envelope on `OP_DEBUG_STR` (`0xfe67`)

Calling convention (68k / Mixed Mode stub invoking `0xfe67`):
- `0(sp)`: dummy 4-byte return-address slot.
- `4(sp)`: 32-bit guest pointer to the Pascal string (`length` byte followed by `length` bytes, `<= 255` payload bytes total).
- Zero `D0..D3` before executing `0xfe67`.
- On return, read the reply registers directly from `D0..D3`.

A guest message begins with the 14-byte ASCII prefix `"[SHEEP-HYBRID]"` followed by a fixed 40-byte big-endian header and an op-specific inline payload:
- Minimum frame length: `14 + 40 = 54` bytes.
- Maximum inline payload inside one Pascal string: `255 - 54 = 201` bytes.

`1.0` carries no legacy shims: envelopes with `proto_major != 1` or `proto_minor != 0` (including `0.1..0.4`) are rejected with `HYBRID_ERR_BAD_VERSION`. Wire opcodes `0x0001..0x000E` are frozen verbatim from `0.4`.

### Fixed 40-Byte Big-Endian Header

| Offset | Size | Field | Type |
| --- | --- | --- | --- |
| `0` | `2` | `proto_major` | `u16` (`1` in `1.0`) |
| `2` | `2` | `proto_minor` | `u16` (`0` in `1.0`) |
| `4` | `2` | `op` | `u16` opcode |
| `6` | `2` | `flags` | `u16` (op-specific; must be `0` unless documented) |
| `8` | `4` | `boot_epoch` | `u32` (`0` allowed on `HELLO` only; all other ops require exact current epoch) |
| `12` | `4` | `session_id` | `u32` |
| `16` | `4` | `session_gen` | `u32` |
| `20` | `4` | `viewport_gen` | `u32` |
| `24` | `4` | `request_id` | `u32` |
| `28` | `4` | `doc_handle` | `u32` (threaded through `SUBMIT`, `RENDER_TILE`, `STREAM_BEGIN`, and `STREAM_COMMIT`) |
| `32` | `4` | `expected_rev` | `u32` |
| `36` | `4` | `payload_len` | `u32` (must equal `frame_len - 54`) |

### Guest Memory Safety Rules

For every op that reads from or writes to a guest buffer:
- The host validates every 4 KiB page via `Uc3GuestMem` before copying.
- No guest pointer is ever retained past the `0xfe67` return.
- LowMem (`< 0x2000`), ROM, MMIO, SheepMem, KernelData/KernelData2, flat-no-MMU spans, out-of-RAM spans, and physical aliases overlapping any active UnClassic session page are rejected with `HYBRID_ERR_FORBIDDEN_MEM` on both reads and writes.
- Discontiguous VM-on translated pages are copied page-by-page after full-range validation.
- For `POLL`, if `guest_write_bytes.size() > out_cap`, the host returns `HYBRID_ERR_OVERFLOW` and writes zero bytes. If validation fails on any destination page, the host returns `HYBRID_ERR_FORBIDDEN_MEM` and writes zero bytes.
- For `STREAM_CHUNK` with `flags = 1` (download credit grant), `guest_buf_addr` and `chunk_len` must both be `0` and guest memory validation is skipped.

### Opcodes and Inline Payloads (`1.0`)

All multi-byte inline payload fields are big-endian and start at frame byte offset `54`.

| Opcode | Name | Flags | Inline payload | Reply (`D0..D3`) |
| --- | --- | --- | --- | --- |
| `0x0001` | `HELLO` | `0` | 0 bytes | `D0 = ok \| caps`, `D1 = 0x00010000`, `D2 = boot_epoch`, `D3 = 32768` |
| `0x0002` | `OPEN_BEGIN` | `0` | 16B: `manifest_guest_addr(u32)`, `manifest_len(u32 == 220)`, `pef_len(u32)`, `payload_len(u32)` | `D0 = ok`, `D1 = session_id`, `D2 = session_gen`, `D3 = 32768` |
| `0x0003` | `OPEN_CHUNK` | `flags & 1` (`0`=PEF, `1`=payload) | 12B: `chunk_offset(u32)`, `guest_buf_addr(u32)`, `chunk_len(u32, 1..32768)` | `D0 = ok`, `D1 = bytes_received`, `D2 = bytes_remaining`, `D3 = 0` |
| `0x0004` | `OPEN_COMMIT` | `0` | 0 bytes | `D0 = ok` (or `DISABLED`, `PENDING_APPROVAL`, `UNAPPROVED`, `REVOKED`, `QUOTA_EXCEEDED`, `MALFORMED`), `D1 = session_id`, `D2 = session_gen`, `D3 = 0` |
| `0x0005` | `SUBMIT` | `0` | 12B: `app_op(u32)`, `req_guest_addr(u32)`, `req_len(u32, 0..32768)` | `D0 = ok`, `D1 = request_id`, `D2 = is_dedup_replay`, `D3 = queue_depth_or_evt` |
| `0x0006` | `POLL` | `0` | 8B: `out_guest_addr(u32)`, `out_cap(u32, 0..262144)` | `D0 = ok \| event_kind` (see `POLL` register table below), or `HYBRID_ERR_NO_DATA` / `HYBRID_ERR_OVERFLOW` |
| `0x0007` | `STREAM_BEGIN` | `flags & 1` (`0`=upload, `1`=download) | 16B: `stream_kind(u32)`, `total_bytes(u32; must be 0 when flags=1)`, `meta_addr(u32)`, `meta_len(u32, 0..4096)` | `D0 = ok`, `D1 = stream_id`, `D2 = initial_credit_chunks(4)`, `D3 = 32768` |
| `0x0008` | `STREAM_CHUNK` | `flags & 1` (`0`=upload chunk, `1`=download credit grant) | 16B: `stream_id(u32)`, `seq(u32; grant_credits 1..4 when flags=1)`, `guest_buf_addr(u32; 0 when flags=1)`, `chunk_len(u32; 1..32768 when flags=0, 0 when flags=1)` | `D0 = ok`, `D1 = stream_id`, `D2 = credits_avail`, `D3 = bytes_received_or_delivered` |
| `0x0009` | `STREAM_COMMIT` | `flags & 1` (`0`=upload, `1`=download) | 8B: `stream_id(u32)`, `sha256_guest_addr(u32; 0 omits digest)` | `D0 = ok`, `D1 = stream_id`, `D2 = total_bytes`, `D3 = 0` |
| `0x000A` | `VIEWPORT_OPEN` | `0` | 8B: `width(u16)`, `height(u16)`, `tile_size(u16=256)`, `max_inflight(u16=1..2)` | `D0 = ok`, `D1 = viewport_gen`, `D2 = max_inflight`, `D3 = 0` |
| `0x000B` | `TILE_ACK` | `0` | 8B: `viewport_gen(u32)`, `tile_seq(u32)` | `D0 = ok`, `D1 = credits_avail`, `D2 = tile_seq`, `D3 = tile_inflight` |
| `0x000C` | `CANCEL` | `0` | 4B: `target_request_id(u32)` | `D0 = ok`, `D1 = target_request_id`, `D2 = found`, `D3 = 0` |
| `0x000D` | `CLOSE` | `0` | 0 bytes | `D0 = ok`, `D1 = session_id`, `D2 = 0`, `D3 = 0` |
| `0x000E` | `RENDER_TILE` | `0` | 12B: `x(i32)`, `y(i32)`, `w(u16, 1..256)`, `h(u16, 1..256)` | `D0 = ok`, `D1 = request_id`, `D2 = viewport_gen`, `D3 = 0` (or `HYBRID_ERR_UNAPPROVED` if tiles disallowed, `HYBRID_ERR_BUSY` if `max_inflight` reached, `HYBRID_ERR_MALFORMED` if `w`/`h` invalid) |

Any opcode outside `0x0001..0x000E` returns `HYBRID_ERR_MALFORMED`. When no broker backend is attached, `OPEN_BEGIN..RENDER_TILE` return `HYBRID_ERR_DISABLED`.

## 4. Bidirectional Streaming Semantics (`1.0`)

### 4.1 Upload Stream Binding (`flags = 0`)
1. Guest sends `STREAM_BEGIN (flags=0, kind, total_bytes, meta_addr, meta_len <= 4096)` with `doc_handle` in the 40B header.
2. Guest sends credit-paced `STREAM_CHUNK (flags=0, stream_id, seq, buf_addr, chunk_len <= 32768)` chunks.
3. Guest sends `STREAM_COMMIT (flags=0, stream_id, sha256_guest_addr)` with `doc_handle` in the 40B header.
4. Worker verifies `received == total_bytes` and optional SHA-256, immediately frees its C++ staging buffer and erases the stream entry.
   - If the module declares `HYBRID_FEAT_STREAMS` (`0x0002`), the worker copies `meta` and `data` into Wasm linear memory (re-fetching `WebAssembly.Memory.buffer` after each `sh_alloc`), releases its local C++ staging copies before calling `sh_stream_commit`, reads up to `65536` response bytes, calls `sh_free` on all allocations, and returns the module result. If `rc >= 0`, broker emits `HYBRID_EVT_JOB_REPLY (d1=stream_id, d2=total_bytes, d3=resp_len, payload=resp_bytes)`. If `rc < 0`, broker emits `HYBRID_EVT_JOB_ERROR (d1=stream_id, d2=HYBRID_ERR_CODE_INTERNAL, d3=0)`.
   - If the module does not declare `HYBRID_FEAT_STREAMS`, broker emits `HYBRID_EVT_JOB_REPLY (d1=stream_id, d2=total_bytes, d3=32, payload=sha256)`.

### 4.2 Credit-Paced Download Stream (`flags = 1`)
1. Guest sends `STREAM_BEGIN (flags=1, kind, total_bytes=0, meta_addr, meta_len <= 4096)` with `doc_handle` in the 40B header. Requires `HYBRID_FEAT_STREAMS` (otherwise `HYBRID_ERR_UNAPPROVED`).
2. Broker returns `D0=ok, D1=stream_id, D2=4, D3=32768`.
3. Worker calls `sh_stream_export(doc_handle, kind, meta_ptr, meta_len, out_len_ptr)`, validates `data_ptr > 0`, reads `u32` little-endian `out_len`, enforces quota and memory bounds, copies bytes into worker download staging state, computes SHA-256, immediately calls `sh_free` on all Wasm allocations, and sends a 40-byte summary `[stream_id, total_bytes, sha256]` back to the broker (never a multi-MiB IPC frame).
4. Broker emits `HYBRID_EVT_STREAM_CREDIT (d1=stream_id, d2=total_bytes, d3=0)` so the guest learns exact `total_bytes`, then pulls up to 4 slices (`<= 32768` bytes each) over internal worker IPC (`STREAM_READ`, not a guest wire opcode) and queues `HYBRID_EVT_STREAM_CHUNK (d1=stream_id, d2=seq, d3=chunk_len)`.
5. After polling chunks, the guest replenishes credits by calling `STREAM_CHUNK (flags=1, stream_id, seq=grant_credits(1..4), buf_addr=0, chunk_len=0)`. `grant_credits == 0` or `> 4` returns `HYBRID_ERR_MALFORMED`; overflowing the 4-chunk inflight window returns `HYBRID_ERR_BUSY`.
6. Once `delivered == total_bytes`, the guest calls `STREAM_COMMIT (flags=1, stream_id, sha256_guest_addr)`. Broker verifies `delivered == total_bytes` and optional SHA-256 match (on mismatch, returns `HYBRID_ERR_MALFORMED` and erases both broker and worker download state), instructs the worker to erase its download staging state, and emits `HYBRID_EVT_JOB_REPLY (d1=stream_id, d2=total_bytes, d3=32, payload=sha256)`.
7. `CANCEL (target=stream_id)` or `CLOSE` immediately releases both broker and worker stream state (upload and download) and purges any unpolled `HYBRID_EVT_STREAM_CHUNK` events for that stream.

## 5. Reply Registers (`D0..D3`)

Every message carrying the `"[SHEEP-HYBRID]"` prefix is consumed cleanly by the host bridge, even when disabled, and never leaks to `WarningAlert`.

- `(D0 & 0xFFFF8000) == 0x53480000`: OK response (`D0` low 15 bits hold status/capability/event kind).
- `(D0 & 0xFFFF8000) == 0x53488000`: Error response (`D0` low 15 bits hold error code).
- `D0 == 0x00000000`: Host service absent (e.g. older build that did not consume the trap).

### `POLL` Event Kinds and Explicit `D1/D2/D3` Contract (`D0 = 0x53480000 | kind`)

| Kind | `D0` | Name | `D1` | `D2` | `D3` |
| --- | --- | --- | --- | --- | --- |
| `1` | `0x53480001` | `HYBRID_EVT_JOB_REPLY` | `req_id` or `stream_id` | `doc_rev` (dispatch) or `total_bytes` (stream) | `resp_len` (bytes written to `out_guest_addr`) |
| `2` | `0x53480002` | `HYBRID_EVT_JOB_ERROR` | `req_id` or `stream_id` | `err_code` | `0` |
| `3` | `0x53480003` | `HYBRID_EVT_TILE_FRAME` | `viewport_gen` | `tile_seq` | `byte_len` (`w * h * 4`, straight-alpha sRGB `RGBA8` tightly packed, written to `out_guest_addr`) |
| `4` | `0x53480004` | `HYBRID_EVT_STREAM_CREDIT` | `stream_id` | `credits_avail` (upload) or `total_bytes` (download begin) | `0` |
| `5` | `0x53480005` | `HYBRID_EVT_STREAM_CHUNK` | `stream_id` | `seq` | `byte_len` |
| `6` | `0x53480006` | `HYBRID_EVT_OPEN_READY` | `session_id` | `module_abi_ver` (`0x00010000`) | `0` |
| `7` | `0x53480007` | `HYBRID_EVT_SESSION_CLOSED` | `session_id` | `err_code` | `0` |

### Error Codes (`1.0`)

| Code | `D0` | Name |
| --- | --- | --- |
| `1` | `0x53488001` | `HYBRID_ERR_DISABLED` |
| `2` | `0x53488002` | `HYBRID_ERR_BAD_VERSION` |
| `3` | `0x53488003` | `HYBRID_ERR_MALFORMED` |
| `4` | `0x53488004` | `HYBRID_ERR_STALE_EPOCH` |
| `5` | `0x53488005` | `HYBRID_ERR_STALE_SESSION` |
| `6` | `0x53488006` | `HYBRID_ERR_BUSY` |
| `7` | `0x53488007` | `HYBRID_ERR_OVERFLOW` |
| `8` | `0x53488008` | `HYBRID_ERR_UNAPPROVED` |
| `9` | `0x53488009` | `HYBRID_ERR_FORBIDDEN_MEM` |
| `10` | `0x5348800A` | `HYBRID_ERR_TIMEOUT` |
| `11` | `0x5348800B` | `HYBRID_ERR_CANCELLED` |
| `12` | `0x5348800C` | `HYBRID_ERR_INTERNAL` |
| `13` | `0x5348800D` | `HYBRID_ERR_REVOKED` |
| `14` | `0x5348800E` | `HYBRID_ERR_PENDING_APPROVAL` |
| `15` | `0x5348800F` | `HYBRID_ERR_STALE_REV` |
| `16` | `0x53488010` | `HYBRID_ERR_WORKER_TRAP` |
| `17` | `0x53488011` | `HYBRID_ERR_WORKER_EXITED` |
| `18` | `0x53488012` | `HYBRID_ERR_QUOTA_EXCEEDED` |
| `19` | `0x53488013` | `HYBRID_ERR_NO_DATA` |

## 6. Snapshot Interaction

When any Hybrid session is active (`ns_hybrid_snapshot_blocked()` returns true), both VM snapshot save and restore are refused because external worker state and approvals live outside guest RAM. Once all Hybrid sessions are closed, snapshot save and restore are allowed again.

## 7. Frozen `1.0` Budgets

- Streaming chunk size: `32768` bytes (`32 KiB`).
- Streaming metadata cap (`NS_HYBRID_MAX_STREAM_META_BYTES`): `4096` bytes (`4 KiB`).
- `POLL` output buffer cap: `262144` bytes (`256 KiB`, matching one `256 x 256` RGBA8 tile).
- Default upload cap: `33554432` bytes (`32 MiB`); stress override cap: `134217728` bytes (`128 MiB`).
- Viewport tiles: up to `256 x 256` RGBA8 (`262144` bytes/tile), max `2` frames in flight per viewport.
- Idle budget: `<= 524288` bytes (`512 KiB`) and `<= 1` tick (`16.6 ms`) per idle pass.

## 8. Conformance Fixtures

Deterministic fixtures live under [`SheepShaver/tools/hybrid/fixtures/v1.0/wire/`](../../../../SheepShaver/tools/hybrid/fixtures/v1.0/wire/) and are indexed with SHA-256 digests in `contracts_v1_0.json`.
They are validated offline by `SheepShaver/tools/tests/test_hybrid_contracts_v10.py` and exercised against the C++ bridge in `SheepShaver/src/hybrid_bridge_test.cpp`.
