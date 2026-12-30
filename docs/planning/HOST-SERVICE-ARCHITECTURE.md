# Host Service Architecture

This document is the durable reference for SheepStation's app-agnostic `OP_DEBUG_STR` (`0xfe67`) host service substrate: shared dispatch registry, boot epoch, policy helpers, guest memory isolation, double-buffered SHM surface helpers, and helper process supervision.

> **Status (Wave 2.6 Hybrid 1.1):** Wave 1 (`#280`, `#287`, `Apps#33`) and Wave 2 (`#292`, `#293`, `Apps#35`) are merged on `main`. `main` carries the shared host-service substrate, the opt-in Host Web Service (`SHEEP-WEBVIEW v1.0`), and the opt-in Hybrid Applications runtime (`Hybrid 1.0`, broker, Seatbelt-sandboxed worker, approval store, desktop Settings/approval UI, helper bundling, and host unit CI). Wave 2.5 tightened the shared `secure_json_store` module, desktop `hybrid.enabled` activation toggle, `posix_spawn` worker launch with `SIGTERM` unmasking, snapshot-save blocking after Gestalt registration, and the lock-free `HostServiceRegistry` prefix filter. Wave 2.6 adds backwards-compatible [Hybrid 1.1](../hybrid/contracts/v1.1/README.md) (`SURFACE_OPEN`/`SURFACE_RENDER`/`SURFACE_ACQUIRE` double-buffered `HostShmSurface` with NEON `RGBA8 -> BE ARGB32` scatter and latest-frame coalescing, sanitized `GET_LAST_ERROR` diagnostics, and allow-listed LLVM/lld benign linker exports). Frozen `v1.0` contracts and fixtures remain untouched.

## Overview

Opt-in host services route through one shared registry instead of duplicating dispatch, restart teardown, snapshot gating, guest memory validation, SHM handling, and helper supervision inside `emul_op.cpp` and `vm_snapshot_runtime.cpp`.

All services keep their existing guest ABI and wire contracts untouched (`SHEEP-WEBVIEW v1.0` and `Hybrid 1.0`).

## Capability Lanes (Shared Plumbing, Separate Trust Boundaries)

SheepStation keeps two distinct trust lanes separate while sharing low-level plumbing:

| Lane | Service | Code origin | Trust model | Host policy store |
| --- | --- | --- | --- | --- |
| **Lane A: Hybrid 1.0 (Wave 2 merged)** | `HybridHostService` (`Hybrid 1.0`) | Untrusted, guest-supplied Wasm/compute packages | Sandboxed compute only: Seatbelt-isolated worker spawned via `posix_spawn` over a private `socketpair` (with `POSIX_SPAWN_CLOEXEC_DEFAULT` and unmasked `SIGTERM`), no host file, clipboard, or network access; explicit per-digest or publisher approval and kill-switch | `~/Library/Application Support/SheepStation/hybrid-approvals.json` |
| **Lane B: Host Capabilities (Wave 1 merged)** | `WebViewHostService` (`SHEEP-WEBVIEW v1.0`) | Host-trusted OS service code (macOS `WKWebView`) | Separate `sheepstation-web-helper` process over a Unix domain socket in a private `0700` `mkdtemp` directory (no process-global `umask` mutation), peer-PID verified via `LOCAL_PEERPID` (macOS) or `SO_PEERCRED` (Linux); opt-in by host user setting, ephemeral browser data by default | `~/Library/Application Support/SheepStation/host-services.json` |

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
- **Empty-registry and first-byte fast path**: `has_entries_` and atomic first-byte prefix bitmasks (`first_byte_lo_`, `first_byte_hi_`, `first_byte_hi_bit_`, updated under `mu_` with release semantics) let `dispatch_0xfe67()` return immediately with zero mutex traffic whenever no services are registered or when the first byte of the message cannot match any registered prefix. `snapshot_block_reason()` likewise fast-paths on `has_entries_`.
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

## Host Service Settings UI, Launch Policy, and Bundling

Both Host Web Service (Lane B) and Hybrid Applications (Lane A) are managed in **SheepStation Settings** (`SheepStation/src/settings/app-settings.ts` and `SheepStation/src/settings-window/app-settings.ts`). Their host-owned JSON stores share `SheepStation/src-tauri/src/secure_json_store.rs` (absolute path checks, `0700` parent directory creation refusing symlinked ancestors, `O_NOFOLLOW | O_CLOEXEC`, `fstat` ownership/mode/size guards, bounded reads, and atomic `0600` temp-file replacement with file and directory `fsync`).

`host-services.json` schema (`version: 1`):

```json
{
  "version": 1,
  "webview": {
    "enabled": false,
    "profile_id": null
  },
  "hybrid": {
    "enabled": false
  }
}
```

The `hybrid` section defaults to `{ "enabled": false }` for backwards compatibility with earlier `host-services.json` files lacking that key.

Security and lifecycle properties:

- Written atomically via `secure_json_store.rs` (same-directory temp file, `0600` mode, `fsync`, rename, parent dir `fsync`), refusing symlinked files or parent directories and creating missing parent directories with `0700`.
- Rejects unknown fields, unsupported `version`, corrupt JSON, group/world-writable files, and invalid `profile_id` values (`1..64` ASCII `[A-Za-z0-9._-]`, not `"."` or `".."`). Missing or corrupt files fail closed to disabled and ephemeral when launching `SheepShaver`.
- Dual-config precedence for both `NS_WEBVIEW` and `NS_HYBRID`: `supervisor.rs` runs `apply_host_webview_launch_env_to_command()` and `apply_hybrid_launch_env_to_command()` so `host-services.json` overrides stale VM `prefs` entries whenever neither caller `vars` nor ambient environment explicitly overrides them:
  - Explicit non-empty caller `NS_HYBRID` / `NS_WEBVIEW` wins.
  - Else explicit non-empty ambient `NS_HYBRID` / `NS_WEBVIEW` wins (empty `""` never shadows ambient or config).
  - Else `host-services.json` sets `"1"` when enabled or `"0"` when disabled so stale `hybrid true` or `webview true` prefs cannot silently enable either service.
  - When `webview.enabled` is `true` with a valid `profile_id`: emits `NS_WEBVIEW=1` and `NS_WEBVIEW_PROFILE_ID=<id>`.
  - When `webview.enabled` is `true` in ephemeral mode (`profile_id: null` or invalid): emits `NS_WEBVIEW=1` and `NS_WEBVIEW_PROFILE_ID=""` so it overrides any stale `webview_profile` in `prefs`.
  - `native_launcher.rs` forwards explicit empty `NS_WEBVIEW_PROFILE_ID=""` via `cmd.env("NS_WEBVIEW_PROFILE_ID", "")` while omitting empty `NS_WEBVIEW=""` so an empty caller entry never shadows ambient `NS_WEBVIEW="0"`. Empty `NS_WEBVIEW=""` is treated as unset (matching `host_policy.h::ns_host_parse_bool_env`).
  - Explicit falsy non-empty `NS_WEBVIEW` values (such as `"0"`, `"false"`, `"no"`) skip attaching `NS_WEBVIEW_PROFILE_ID`.
- Helper resolution checks `NS_WEBVIEW_HELPER_BIN` first (authoritative when non-empty; no silent fallback), then sibling `sheepstation-web-helper` next to `SheepShaver`, requiring an executable regular file.
- **Clear Saved Browser Data** invokes `sheepstation-web-helper --delete-profile-id <profile_id>` directly (no shell) with a 10-second bounded `try_wait` timeout and `kill` + `wait` cleanup on timeout. In the desktop app, `clear_host_webview_profile` executes this work asynchronously via `tauri::async_runtime::spawn_blocking` so the main UI thread never stalls.
- The Settings UI keeps an explicit `hostWebViewProfileDraft` in `AppStore`: typing updates the draft without firing blur saves, validation errors keep the typed draft intact, saves occur only on **Save Profile ID** click or `Enter`, busy guards prevent overlapping mutations (including re-checking `hostWebViewBusy` after confirmation before clearing), and clearing saved browser data targets the saved profile while preserving any unsaved draft.
- The **Hybrid Applications** card exposes the **Enable Hybrid Applications** toggle (`set_hybrid_enabled`), a status badge (**Disabled**, **Active**, or **Kill Switch Active**), the JSON/env kill-switch, and package/publisher approval and revocation tables.

IPC commands registered in `SheepStation/src-tauri/src/main.rs` and mirrored in `ipc_codegen.rs` and `src/shared/ipc-types.ts`:

- `get_host_webview_settings`: returns `HostWebViewSettingsView { enabled, profileId, helperFound, helperPath }`.
- `set_host_webview_settings({ enabled, profileId })`: atomically updates `host-services.json` and returns `HostWebViewSettingsView`.
- `clear_host_webview_profile({ profileId })`: async command that validates `profileId`, runs `sheepstation-web-helper --delete-profile-id <profileId>` on a blocking worker, and returns `HostWebViewSettingsView`.
- `get_hybrid_policy`: returns `HybridPolicyView` (including `hybridEnabled`, kill-switch state, entries, trusted publishers, and revoked publishers).
- `set_hybrid_enabled({ enabled })`: atomically updates `hybrid.enabled` in `host-services.json` and returns `HybridPolicyView`.
- `approve_hybrid_package`, `trust_hybrid_publisher`, `revoke_hybrid_entry`, `remove_hybrid_entry`, `revoke_hybrid_publisher`, `unrevoke_hybrid_publisher`, `set_hybrid_kill_switch`: manage `hybrid-approvals.json` and return `HybridPolicyView`.

### Release `.app` Helper Bundling

`SheepStation/tools/package-release.py` parameterizes optional sibling host-service helper discovery, staging, Mach-O rewriting, bottom-up signing, and verification via `HOST_SERVICE_HELPERS`. It stages optional `sheepstation-web-helper` and `sheepstation-hybrid-worker` executables into `Contents/Helpers/SheepStation Machine.app/Contents/MacOS/`, and stages required non-Mach-O helper data files (`hybrid_worker.sb`) into `Contents/Helpers/SheepStation Machine.app/Contents/Resources/` (`HELPER_RESOURCES_REL`, rejecting any non-Mach-O data file placed under `Contents/MacOS/` because Apple `codesign` forbids non-Mach-O files there). `HybridBroker::resolve_worker_sb()` preserves sibling `hybrid_worker.sb` next to the executable for dev/build-tree runs and falls back to `../Resources/hybrid_worker.sb` when running from the packaged helper bundle:

- Signed bottom-up with `SheepShaver/src/webview_helper.entitlements` and `SheepShaver/src/hybrid_worker.entitlements`. Helpers carry `com.apple.security.cs.allow-jit` only where required and must not carry `com.apple.security.cs.allow-unsigned-executable-memory`, `com.apple.security.hypervisor`, or media entitlements.
- Participates in closure, `minos`, GPLv2 dylib, helper layout, and strict `codesign --verify` checks with no `--deep` signing.

## Offline Tests

- `make -C SheepShaver host-service-unit-test`: tests `host_policy.h`, `host_guest_mem.h`, `HostServiceRegistry` (including empty-registry and first-byte prefix fast paths, longest-prefix-first matching, restart fallback, and snapshot blocking), and the concurrent reader-writer lifecycle barrier.
- `make -C SheepShaver host-shm-surface-unit-test`: tests `host_shm_surface.{h,cpp}` (sizing overflow guards, immediate unlink, truncated-fd rejection, NEON/scalar scatter with mid-pixel splits and gap/overflow checks) and `host_helper_supervisor.{h,cpp}` (bounded reaping, FD isolation, env scrubbing, `SIGTERM` unmasking under blocked parent mask, and `0700` `mkdtemp` cleanup).
- `make -C SheepShaver webview-bridge-unit-test`: tests `webview_bridge.cpp` (`SHEEP-WEBVIEW v1.0` `0xfe67` dispatch, URL scheme/loopback validation, guest memory LowMem and peer-page isolation, and restart teardown).
- `make -C SheepShaver webview-broker-unit-test`: builds `sheepstation-web-helper` and tests `WebViewBroker` end-to-end against the real `WKWebView` helper (URL blocking, SHM BE ARGB32 frame delivery, input/hover/resize/mute, tab ID reuse within `NS_WEBVIEW_MAX_TABS`, cookie persistence/ephemeral isolation, and zero orphan helpers).
- `make -C SheepShaver hybrid-bridge-unit-test`: tests `hybrid_bridge.cpp` (`Hybrid 1.0` `0xfe67` dispatch, bounds, and restart teardown).
- `make -C SheepShaver hybrid-broker-unit-test`: builds `sheepstation-hybrid-worker` and tests `HybridBroker`, `HybridApprovalStore`, Seatbelt isolation, signing/revocation, kill-switch, streaming, hardening guards, and prompt `SIGTERM` termination under a blocked parent signal mask.
- `make -C SheepShaver hybrid-e2e-bridge-broker-unit-test`: tests `hybrid_bridge` + `HybridBroker` + `sheepstation-hybrid-worker` end-to-end.

## Remaining Work (Wave 3 and Optional v1.1)

- Wave 3: full packaged `.app` end-to-end smoke verification of both opt-in lanes (default-off checks, live enable/disable across relaunch, and approval flow inside Mac OS 9.2.2).
- Optional `v1.1`: Linux helper FD-close parity (`close_range` / `/proc/self/fd`) if out-of-process helpers expand beyond macOS, richer package metadata display in Settings, and optional policy export/import.
