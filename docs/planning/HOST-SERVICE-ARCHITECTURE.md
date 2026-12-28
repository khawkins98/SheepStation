# Host Service Architecture

This document is the durable reference for SheepStation's app-agnostic `OP_DEBUG_STR` (`0xfe67`) host service substrate: shared dispatch registry, boot epoch, policy helpers, guest memory isolation, double-buffered SHM surface helpers, and helper process supervision.

> **Status (PR 1A, substrate only):** `main` currently carries only the app-agnostic substrate with zero services registered. Concrete opt-in services (Hybrid Applications in Lane A and Host Web Service in Lane B), along with their brokers, helpers, Settings UI, config stores, and release `.app` helper bundling, follow in PR 1B and Wave 2.

## Overview

Opt-in host services will route through one shared registry instead of duplicating dispatch, restart teardown, snapshot gating, guest memory validation, SHM handling, and helper supervision inside `emul_op.cpp` and `vm_snapshot_runtime.cpp`.

With zero services registered on `main`, the emulator hooks are zero-behavior-change:

- `dispatch_0xfe67()` returns `false` via a lock-free atomic flag (`has_entries_`) without invoking the dispatch context builder or taking any mutex.
- `reset_on_guest_restart()` advances the shared `BootEpoch` under the lifecycle barrier and broadcasts to zero registered services.
- `snapshot_block_reason(is_restore)` returns `nullptr` immediately via `has_entries_`.

## Planned Capability Lanes (PR 1B and Wave 2)

When concrete services land, SheepStation will keep two distinct trust lanes separate while sharing low-level plumbing:

| Lane | Service | Code origin | Trust model | Host policy store |
| --- | --- | --- | --- | --- |
| **Lane A: Hybrid 1.0** | `HybridHostService` (PR 1B / Wave 2) | Untrusted, guest-supplied Wasm/compute packages | Sandboxed compute only: Seatbelt-isolated worker over a private `socketpair` + `execve`, no host file, clipboard, or network access; explicit per-digest or publisher approval and kill-switch | `hybrid-approvals.json` |
| **Lane B: Host Capabilities** | `WebViewHostService` (Wave 2) | Host-trusted OS service code (macOS `WKWebView`) | Separate helper process over a Unix domain socket in a private `0700` `mkdtemp` directory (no process-global `umask` mutation), peer-PID verified via `LOCAL_PEERPID` (macOS) or `SO_PEERCRED` (Linux); opt-in by host user setting, ephemeral browser data by default | `host-services.json` |

Sharing low-level plumbing (prefix dispatch, guest memory guards, SHM scatter, and bounded reaping) must never merge those trust boundaries.

## Core Registry: `HostServiceRegistry` (`0xfe67`)

Files:

- `SheepShaver/src/include/host_service.h`
- `SheepShaver/src/host_service.cpp`
- `SheepShaver/src/host_service_test.cpp`

Key pieces:

- **`BootEpoch`**: `ns_host_boot_epoch()` and `ns_host_advance_boot_epoch()` provide a shared monotonic nonzero machine boot epoch (starts at `1`, wraps `0 -> 1`).
- **`IHostService`**: interface implemented by each opt-in service:
  - `name()`: human-readable identifier.
  - `wire_prefix()` / `wire_prefix_len()`: `0xfe67` string prefix owned by the service.
  - `sync_enabled()`: reads env/pref state and lazily registers the backend when enabled.
  - `dispatch(buf, len, ctx, out_d)`: handles one matched `0xfe67` call.
  - `on_guest_restart(new_epoch)`: tears down session state for the new epoch.
  - `snapshot_block_reason(is_restore)`: returns `nullptr` when safe, or a user-facing refusal string.
- **Longest-prefix-first matching**: `register_service()` stores entries sorted by descending `prefix_len`, so a longer prefix always wins over a shorter prefix. Duplicate prefixes from a different service pointer, null pointers, and empty prefixes are rejected.
- **Empty-registry fast path**: `has_entries_` (updated under `mu_` with release semantics) lets `dispatch_0xfe67()` and `snapshot_block_reason()` return immediately with zero mutex traffic while no services are registered.
- **C++11 reader-writer lifecycle barrier**:
  - `lifecycle_mu_` and `lifecycle_cv_` coordinate `active_dispatches_` and `resetting_`.
  - Multiple `dispatch_0xfe67()` calls run concurrently while `resetting_` is false.
  - `reset_on_guest_restart()` sets `resetting_`, waits for in-flight dispatches to drain, advances `BootEpoch`, calls every registered service's `on_guest_restart(new_epoch)`, and then wakes waiting dispatches.
  - `reset_on_guest_restart_or_fallback(prefix, fallback_reset)` runs the same barrier while allowing standalone unit tests to synchronize teardown when no service owns `prefix`.
  - Lock ordering invariant: `lifecycle_mu_` and `mu_` are never nested.
- **Minimal emulator hooks**:
  - `SheepShaver/src/emul_op.cpp`: calls `ns_host_services().reset_on_guest_restart()` in `EmulOpResetGuestServices()`, and calls `ns_host_services().dispatch_0xfe67(str, pstr_len, ...)` inside `OP_DEBUG_STR` right after `[SHEEPSTATION-POINTER]` and before falling through to `WarningAlert`. The context lambda lazily wires `uc3_make_mem_ops()` and calls `unclassic.collectActivePeerPages()` only when a registered service matches and reports enabled.
  - `SheepShaver/src/Unix/vm_snapshot_runtime.cpp`: queries `ns_host_services().snapshot_block_reason(is_restore)` on both snapshot save (`false`) and restore (`true`).

## Shared Primitives

### 1. Policy and Wire Helpers (`host_policy.h`)

Header-only C / C++11 / C++17 helpers:

- `ns_host_parse_bool_env(env_val, default_val)`: ASCII case-insensitive `"1"`, `"true"`, and `"yes"` return `1`; any other non-empty env value fails closed to `0`; null or empty falls back to `default_val`.
- `ns_host_str_eq_ascii_ci(a, b)` and `ns_host_ascii_lower(c)`.
- Big-endian wire helpers: `ns_host_read_be16`, `ns_host_read_be32`, `ns_host_write_be16`, `ns_host_write_be32`.

### 2. Guest Memory Isolation (`host_guest_mem.h`)

Header-only wrappers around `Uc3GuestMemOps` and `Uc3PeerPageFilter` (C++11 and C++17 safe):

- `HostGuestMemPolicy` configures:
  - `min_guest_addr`: optional stricter LowMem floor on logical guest addresses (for example `0x3000`).
  - `min_backing_pa`: optional stricter LowMem floor on resolved backing physical addresses.
  - `use_uc3_validate_range`: selects full range validation vs. `checkForbiddenRange` plus per-page resolution.
- `ns_host_guest_collect_write_chunks()` resolves every 4 KiB page, enforces both LowMem floors, rejects any UnClassic peer physical page (`peer_pages->contains(backing_pa >> 12)`), and coalesces contiguous host-pointer spans into `HostGuestChunk` entries before any byte is copied.
- `ns_host_guest_read()` and `ns_host_guest_write()` enforce the same validation before reading or writing guest RAM.
- Non-`__APPLE__` builds fail closed (return `false`). No guest pointer is retained beyond the call.
- Supported by the non-mutating `Uc3GuestMem::collectLivePeerPagesConst()` / `UnclassicSessions::collectActivePeerPages()` / `UnclassicBridge::collectActivePeerPages()` helpers so sibling host services can exclude active UnClassic peer physical pages without modifying slot caches.

### 3. Double-Buffered SHM Surface (`host_shm_surface.{h,cpp}`)

Files:

- `SheepShaver/src/include/host_shm_surface.h` (C++11 and C++17 compatible)
- `SheepShaver/src/host_shm_surface.cpp` (compiled with `-std=c++17`)
- `SheepShaver/src/host_shm_surface_test.cpp`

Provides:

- `HostShmSurfaceHeader`: canonical 64-byte (`static_assert` verified) double-buffered header with `magic`, atomic `seq`, `active_idx`, `width`, `height`, `rowbytes`, `buf_bytes`, and `reserved[9]`.
- Overflow-safe sizing: `ns_shm_round_page()` rounds to 16 KiB (safe on 4 KiB Linux and 16 KiB Apple Silicon pages), and `ns_shm_total_bytes()` uses 64-bit arithmetic, returning `0` on zero dimensions or overflow.
- `ns_shm_validate_fd()`: `fstat`-before-`mmap` guard verifying backing size and file type (accepts macOS `shm_open()` `(st_mode & S_IFMT) == 0` and Linux `S_ISREG`), preventing `SIGBUS` from a truncated fd.
- `ns_shm_create_and_map()`: creates SHM with `O_CREAT | O_EXCL | O_RDWR` (`0600`), sets `FD_CLOEXEC`, `ftruncate`s, `mmap`s, zeroes and initializes header, and immediately unlinks the name so the backing object lives only via open fds.
- `ns_shm_scatter_bgra_to_beargb()`: converts BGRA32-LE (`[B,G,R,A]`) into BE ARGB32 (`[A,R,G,B]`) across validated `HostGuestChunk` spans (handles arbitrary mid-row and mid-pixel splits, rejects gaps, overflow, and `>65536` chunks). On ARM64, the fast path uses NEON acceleration.

### 4. Helper Process Supervision (`host_helper_supervisor.{h,cpp}`)

Files:

- `SheepShaver/src/include/host_helper_supervisor.h`
- `SheepShaver/src/host_helper_supervisor.cpp` (compiled with `-std=c++17`)

Provides:

- Stateless utilities: `ns_host_executable_dir()`, `ns_host_set_cloexec()`, `ns_host_set_nonblock()`, `ns_host_set_nosigpipe()`, `ns_host_wait_pid_reap_bounded()` (EINTR-safe bounded wait with optional immediate `SIGKILL`), `ns_host_send_all_deadline()`, and `ns_host_recv_all_scm_deadline()` (single `SCM_RIGHTS` fd capture with `MSG_CMSG_CLOEXEC` when available plus `FD_CLOEXEC` via `fcntl`, closes extra fds, cleans up on `MSG_CTRUNC`).
- `HostUnixHelperSession` + `HostUnixHelperConfig`: manages a lazily spawned helper over a Unix domain socket created inside a private `0700` `mkdtemp` directory (avoiding process-global `umask` mutation), spawned via `posix_spawn` with:
  - `POSIX_SPAWN_CLOEXEC_DEFAULT` plus explicit `STDOUT_FILENO`/`STDERR_FILENO` inheritance (macOS/BSD-only; Linux would need `close_range()` or `/proc/self/fd` closing in a follow-up if Linux helpers are added) and minimal environment scrubbing.
  - `POSIX_SPAWN_SETSIGMASK` (on all POSIX platforms where defined, including macOS and Linux) copying the calling thread's mask via `pthread_sigmask` and clearing `SIGTERM` with `sigdelset`. This matches `ns_term_route.h`: on macOS the emulator blocks `SIGTERM` process-wide and `posix_spawn` does not run `pthread_atfork` handlers, so unmasking ensures spawned helpers still respond to process-group `SIGTERM`.
  - Peer-PID verification on `accept()` using `LOCAL_PEERPID` (checking `plen == sizeof(peer_pid)`) on macOS and `SO_PEERCRED` (`__linux__`) on Linux (`cred.pid == child`).
  - Framed `[u32 len_le][u32 type_le]` requests with optional `SCM_RIGHTS` fd passing (setting `FD_CLOEXEC` on received fds), unexpected child restart detection (`out_restarted`), and bounded graceful-then-kill reaping on shutdown (using `graceful_reap_ms_` as the graceful shutdown frame timeout).

## Adding a New Host Service

To add an opt-in host service in PR 1B, Wave 2, or later without bloating `emul_op.cpp` or `vm_snapshot_runtime.cpp`:

1. Define the service wire contract (unique prefix, framing, version, bounds, and fail-closed defaults) in its own header.
2. Reuse shared primitives:
   - `host_policy.h` for env/pref bool parsing and big-endian decoding.
   - `host_guest_mem.h` with an explicit `HostGuestMemPolicy` (enforce LowMem floor and UnClassic peer page filter).
   - `host_shm_surface.{h,cpp}` if transferring pixel surfaces.
   - `host_helper_supervisor.{h,cpp}` if spawning an out-of-process helper (keep Seatbelt/sandbox isolation tailored to the trust lane).
3. Implement `IHostService` (`name`, `wire_prefix`, `wire_prefix_len`, `sync_enabled`, `dispatch`, `on_guest_restart`, `snapshot_block_reason`).
4. Register the singleton once via `ns_host_services().register_service(...)`. No new `case` branch, restart call, or snapshot check is needed in `emul_op.cpp` or `vm_snapshot_runtime.cpp`.
5. Keep trust boundaries separate between untrusted guest-supplied code (Lane A) and host-trusted OS capabilities (Lane B).
6. Add unit tests for prefix dispatch, guest memory bounds, restart teardown, snapshot blocking, and (if applicable) host config validation.

## Offline Tests

- `make -C SheepShaver host-service-unit-test`: tests `host_policy.h`, `host_guest_mem.h`, `HostServiceRegistry` (including empty-registry fast path, longest-prefix-first matching, restart fallback, and snapshot blocking), and the concurrent reader-writer lifecycle barrier.
- `make -C SheepShaver host-shm-surface-unit-test`: tests `host_shm_surface.{h,cpp}` (sizing overflow guards, immediate unlink, truncated-fd rejection, NEON/scalar scatter with mid-pixel splits and gap/overflow checks) and `host_helper_supervisor.{h,cpp}` (bounded reaping, FD isolation, env scrubbing, `SIGTERM` unmasking under blocked parent mask, and `0700` `mkdtemp` cleanup).
