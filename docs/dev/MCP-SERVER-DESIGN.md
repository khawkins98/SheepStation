# In-App MCP Server Design: Threat Model and Architecture (`#160` / D1)

> **Status:** Design for maintainer sign-off (`#160` D1, Wave 0). No Wave 4 MCP code (`#161` D2 / `#162` D3) starts until explicit maintainer approval of transport, consent capabilities, and placement.
> **Parent epic:** `#154` (guest-driving API) under `#98`.
> **Supersedes:** The early `"lifecycle verbs only"` placeholder item in closed `#78` (while retaining its `127.0.0.1`, `Origin`, and token rules from Ptolemy `dadanobel/ptolemy#14` as the HTTP threat baseline).

---

## 0. Placement Confirmation, Pre-Approved Defaults, and Rejected Alternatives

### 0.1 Confirmed placement: Tauri-free Rust core in `SheepStation/core`

One Rust implementation lives under `SheepStation/core/src/mcp/` with **zero `tauri` imports**:

- **Core responsibilities:** Session binding, tool registry, policy & capability consent engine, pairing token store, audit sink, user-input priority latch, and hand-written JSON-RPC 2.0 MCP protocol engine.
- **Two consumers linking the exact same core:**
  1. **`SheepStation.app`** embeds the core, wires UI consent prompts, Settings toggles, active-control indicator, and VM lifecycle hooks (in current `main.rs`, and planned `supervisor.rs` post-`#98` 4D), and starts the listener **only** when at least one Mac has `"Allow automation (MCP)"` enabled.
  2. **Headless dev/CI binary (`mcp-headless`)** links the exact same core for developer and offline test workflows against an owned slot session (excluded from packaged `.app` bundles).

**Why this placement is mandatory in shipping builds:**
`SheepShaver/src/Unix/rpc_server.cpp:111-125, 321-330, 2541` authorizes console input (`RPC_METHOD_INPUT_POINTER` 56, `INPUT_BUTTON` 57, `INPUT_KEY` 58), frame capture (`RPC_METHOD_CONSOLE_FRAME` 46), and control RPCs strictly against `NS_CONSOLE_OWNER_PID`. In shipping builds of `SheepStation.app`, `console_owner_pid()` (`SheepStation/src-tauri/src/main.rs:533-539`) always resolves to `std::process::id()` (the Tauri app PID; `--console-owner-pid` is compiled only under `#[cfg(feature = "ui-test")]`). Furthermore, `SheepStation/core/src/rpc_client.rs` and `console_frame.rs` already implement the engine RPC and SHM frame receiver in Rust.

**Gesture parity mitigation (`#156` Step 2):** `SheepShaver/e2e/sse2e/console_frame.py` keeps Python `RpcConsole` driving code for deterministic E2E gates (`click_when_converged`, `held_menu_review_select`, `capture_region`). Both `src/mcp/` and `sse2e` must pass shared behavior fixtures defined in `#156` Step 2 (`w1-console-facade`). Also, aligned with `#98` item 4D (`main.rs` decomposition), `src/mcp/` starts as a clean standalone module tree rather than adding more code to `main.rs`.

**Shared driver core ([#343](https://github.com/khawkins98/SheepStation/issues/343)):** `SheepStation/core/src/driver/` holds UI decisions that both drivers need, as pure functions: a captured frame and a menu record in, a row or a refusal out. It does no I/O, so each caller keeps its own console ownership, consent, leases and test evidence. MCP calls it directly. The Python harness loads it through the `SheepStation/driver-ffi` library, which `make -C SheepShaver driver-lib` builds, and has no copy of the row finder. The library is a development tool and is not part of the app bundle. Looking up a window, menu item or control by name is still written twice: the harness's version is a general query that also serves its assertions, while MCP's accepts only a target it can prove is usable. `ui-lookup-contract-v1` holds both to the rules they share. [What is shared, and what is not](#what-is-shared-and-what-is-not) lists the rest.

### 0.2 Pre-Approved Defaults (binding, `#154` / `#160`)

1. **Q1 (v1 transport):** `0600` Unix domain socket in SheepStation's Application Support directory + a thin stdio bridge binary (`mcp-stdio-bridge`) launched by MCP clients; loopback HTTP is deferred.
2. **Q2 (Screen-content consent):** Separate `"share screen content"` consent capability from `"observe UI structure"` by default.
3. **Q3 (MCP protocol dependency):** Hand-write the minimal JSON-RPC 2.0 MCP surface over existing `serde_json` (`SheepStation/src-tauri/Cargo.toml:17`); do **not** add `tokio` or async MCP SDKs (avoids compile-time bloat and keeps `package-release.py` GPLv2 dependency licence closure clean).

### 0.3 Rejected Alternatives

| Alternative | Why rejected |
|---|---|
| **Python MCP server** | `#98` Stream 1B retires the ~39 MB bundled CPython 3.13 runtime (`Contents/Resources/python/`) from `SheepStation.app`. A Python server cannot ship in the release app and would create two divergent tool registries/policies. |
| **Listener inside the engine (`SheepShaver` / `SheepStation Machine.app`)** | Violates `#154` Non-goals and `docs/ARCHITECTURE.md` ("App and display processes"): the helper holds the `com.apple.security.cs.allow-jit` and media TCC entitlements (`SheepShaver.entitlements`, `package-release.py:72-78`). Adding an external client listener there widens the JIT/TCC attack surface and bypasses per-Mac app-level consent, pairing, and audit UI. |
| **Separate background daemon** | Cannot hold `NS_CONSOLE_OWNER_PID` in shipping builds (`main.rs:533-539`), cannot present AppKit/WebView consent prompts or window indicators natively, and creates split lifecycle/revocation state. |
| **Async Rust MCP SDK (`tokio` + `rmcp` etc.)** | Pulls dozens of crates into `Cargo.lock` and `app_dependency_problems` / `gplv2_licence_problems` in `SheepStation/tools/package-release.py:1139, 2967`, slows builds, and is unnecessary for a local Unix-socket JSON-RPC 2.0 loop. |

---

## 1. Transport (Q1 Pre-Approved) and Network Listener Audit

### 1.1 Codebase confirmation: zero production network listeners today

Static audit of `SheepStation/src-tauri/src/` confirms **zero production TCP/UDP/HTTP listeners** exist in `src-tauri`:
- `TcpListener::bind("127.0.0.1:0")` appears **only** inside `#[cfg(test)]` unit tests in `printer.rs:1828-1830` and `unclassic_runtime.rs:806, 936` (plus HTTPS test URL assertions in `guest_services/update_cache.rs:72, 247` and loopback download URL tests in `printer.rs:224` and `unclassic_runtime.rs:111`).
- Every production listener in SheepStation and SheepShaver is a local Unix domain socket (`console_frame.rs:15, 64` inside a `0700` temp dir; `rpc_unix.cpp:231, 356` inside a `0700` dir with `0600` socket chmod).

### 1.2 v1 Unix socket + `mcp-stdio-bridge`

- **Socket directory & path:**
  - App Support root: `dirs::data_dir().join("SheepStation")` (`~/Library/Application Support/SheepStation`, consistent with `vm.rs:2123`, `printer.rs:256`, `unclassic_runtime.rs:147`).
  - Create directory `.../SheepStation/mcp/` with mode `0700` (verify `uid == geteuid()` and `(mode & 0o777) == 0o700`, refusing symlinks, matching `rpc_unix.cpp:225-240`).
  - Socket path: `.../SheepStation/mcp/mcp.sock` (check total path length `< 104` bytes for Darwin `sockaddr_un.sun_path`; if `$HOME` exceeds the 104-byte limit, bind in a `0700` per-user directory under `$TMPDIR` or `/tmp/ss-mcp-<uid>/mcp.sock` and publish the verified path in `.../SheepStation/mcp/endpoint` mode `0600` `O_NOFOLLOW`, mirroring `console_frame.rs:47-51` and `rpc_server.cpp:2601-2610`).
  - Permissions: `fchmod`/`chmod(0600)` on the socket so only the same user can connect.
  - **Peer credential verification at `accept()`:** Check `getpeereid(fd)` (`uid == geteuid()`) on macOS (`SO_PEERCRED` on Linux), matching `rpc_server.cpp:2492-2501` and `rpc_client.rs:274-312`.
- **Disabled state:** If **no** Mac has `"Allow automation (MCP)"` enabled, the listener does not start and `mcp.sock` (and `endpoint`) must not exist on disk (`unlink` if stale).
- **Thin stdio bridge (`mcp-stdio-bridge`):**
  - Bundled inside `SheepStation.app/Contents/MacOS/mcp-stdio-bridge` (signed with the app bundle, zero Tauri/WebView dependencies).
  - MCP clients (Claude Desktop, Cursor, Codex, etc.) spawn `SheepStation.app/Contents/MacOS/mcp-stdio-bridge` with newline-delimited JSON-RPC 2.0 on `stdin`/`stdout` (and `--token-file` or `SHEEPSTATION_MCP_TOKEN` / Keychain lookup).
  - **Endpoint resolution & peer verification:** To handle `$HOME` paths whose `.../SheepStation/mcp/mcp.sock` exceeds the Darwin 104-byte `sun_path` limit, `mcp-stdio-bridge` checks `.../SheepStation/mcp/endpoint` first (opening with `O_NOFOLLOW`, verifying `uid == geteuid()` and `0600` inside `0700` `mcp/`) and falls back to `mcp.sock` when no `endpoint` file exists. Immediately after `connect()` and **before** sending any pairing token, `mcp-stdio-bridge` verifies same-UID ownership on the connected socket (`getpeereid()` on macOS, `SO_PEERCRED` on Linux, matching `rpc_client.rs:274-312`), failing closed if the server UID does not match `geteuid()`.
  - **Transparent auth handshake:** Stock MCP clients (Claude Desktop, Cursor, Codex, etc.) send MCP `initialize` first on `stdin` and do not speak `mcp/authenticate`. Therefore, `mcp-stdio-bridge` itself sends the out-of-band `mcp/authenticate` frame (carrying the pairing token) on the Unix socket and consumes the auth-OK reply **before** forwarding `stdin`/`stdout` JSON-RPC 2.0 frames (`initialize`, `notifications/initialized`, `tools/list`, `tools/call`, etc.) 1:1 transparently to the client. Zero business logic or policy lives in the bridge.

### 1.3 Deferred loopback HTTP (future hardening rules if ever enabled)

Loopback HTTP is **not** shipped in v1. If a future client requires HTTP/SSE, it must remain opt-in off by default and enforce all of:
1. Bind strictly to `127.0.0.1:<ephemeral_or_configured_port>` (never `0.0.0.0`, never `::`).
2. Reject any request with a browser `Origin` header not on an explicit allowlist (deny all `http://`, `https://`, `null`, `file://`, `chrome-extension://` origins by default), and reject `OPTIONS` CORS preflights.
3. Require `Authorization: Bearer <token>` on every HTTP request (no query-string tokens, no cookies) compared in constant time, and enforce `Content-Type: application/json` to block HTML form CSRF.

---

## 2. Pairing, Token Issuance, Storage, and Rotation

- **Token format:** 256-bit (32-byte) CSPRNG secret (`SecRandomCopyBytes` / `getrandom`), encoded as `ssmcp_v1_<64-hex>` (or base64url).
- **Client identity & issuance:**
  - User clicks **"Pair New Client..."** in **Settings -> Automation (MCP)** (or the Settings panel of a Mac with MCP enabled), enters a human-readable client label (e.g., `"Claude Desktop"`), and SheepStation creates a `PairedClient { client_id: UUID, name, token_sha256, token_prefix, created_at, last_used_at, grants }`.
  - The raw token is shown **once** in a copyable sheet (and optional `mcp-stdio-bridge` JSON config snippet) and never stored in plaintext in `clients.json`.
  - Optional un-paired handshake UX: if an unknown client connects with no token, the server immediately refuses (`-32001 unauthorized: pair client in SheepStation Settings first`); it never auto-pairs silently on background connection.
- **Storage:**
  - Metadata + SHA-256 hash of each token live in `~/Library/Application Support/SheepStation/mcp/clients.json` inside the `0700` `mcp/` directory, written atomically (`tmp` + `0600` + `rename`), or the token secret itself is placed in macOS Keychain (`service = "com.allaboutken.sheepstation.mcp"`, `account = <client_id>`) when the user copies/saves a bridge profile. Storing only `SHA-256(token)` on the server side (`clients.json`, `0600`) and verifying incoming tokens with constant-time byte comparison ensures reading `clients.json` does not reveal active tokens.
- **Rotation:**
  - Per-client **"Rotate Token"** action in Settings generates a fresh 256-bit token, immediately replaces `token_sha256`, and closes any active socket connections authenticated under the old token.

---

## 3. Consent Capabilities and Prompt Model (Q2 Pre-Approved)

### 3.1 Seven distinct capabilities

Every paired client starts with **zero** capabilities granted for any Mac. Consent is evaluated on `(client_id, vm_id, capability)`:

| Capability ID | User-facing name | What it covers | Risk note |
|---|---|---|---|
| `observe_ui` | **Observe UI structure** | Window titles/bounds, menu bar items, dialog text/items, foreground app, process list, volumes, ExtFS share names, sleep/snapshot status. | **Separated from screen content (Q2).** Text in window titles or dialog boxes may still contain document names or status text. |
| `share_screen` | **Share screen content** | Capture the whole display or a rectangle with `capture_frame`, or compare the pixels locally with `wait_for` and `frame_stable`. | Pixels can contain open user documents, images, email, or passwords shown on screen. |
| `control_input` | **Control keyboard and mouse** | Pointer moves, clicks, converged clicks, held-menu selection, key presses, typed text. | Can interact with any open classic Mac application or Finder window. |
| `agent_verbs` | **Run Guest Agent actions** | `open`, `quit`, `activate`, `list Finder windows` (requires `"Allow automation (MCP)"` + Guest Agent installed). | Sends Apple Events to launch/quit apps or inspect Finder windows. |
| `read_files` | **Read files in Mac OS 9** | `agent_read` (list folders and read files) and `agent_get_script_dictionary` (decode static `'aete'`/`'scsz'` script dictionaries) on every local HFS and HFS Plus disk, System Folder included (needs the same as `agent_verbs`). | **Session only:** there is no Always Allow, and the backend refuses it too. The prompt warns about mail and saved passwords. `agent_verbs` does not include it. |
| `run_scripts` | **Run AppleScript in Mac OS 9** | `agent_run_script`: compile and run AppleScript inside the Guest Agent (10 s default / 30 s max timeout, 16 KB source / 32 KB result; needs `"Allow automation (MCP)"` + Guest Agent + zero writable Shared Folders). | **Session only:** there is no Always Allow, and the backend refuses it too. The prompt warns scripts can read/change files, run apps, reach the network, or leave items behind, and cannot run while a writable Shared Folder is mounted. |
| `lifecycle` | **Control Mac lifecycle** | `pause_vm` / `resume_vm`, `save_snapshot`, `restart_vm`, `shutdown_vm`. | Can restart, suspend, or shut down the running Mac (unsaved work inside Mac OS 9 could be affected). |

### 3.2 Prompt wording and grant choices

When a paired client invokes a tool requiring a capability not yet granted for `(client_id, vm_id)`:
0. No tool asks about a Mac that is off, because no tool can start one and a grant for "this session" would carry into its next run. The call is refused with `stale-session`. All Guest Agent tools (`agent_*`) are also refused without asking when the agent is not armed, and `agent_read`, `agent_get_script_dictionary`, and `agent_run_script` pre-validate arguments before asking. `list_macs` already tells every paired client whether a Mac runs and is armed.
1. The in-flight MCP call blocks on a bounded approval prompt (e.g., 60 s timeout; if no user responds, fail closed as `consent-timeout` / `refused`), while **other** concurrent UI actions stay responsive.
2. SheepStation presents an accessible native/Settings-styled prompt (with VoiceOver labels and keyboard shortcuts):
   - **Title:** `"<Client Name>" wants to <capability phrase> on "<Mac Name>"`
   - **Body (example for `share_screen`):** `"This lets <Client Name> capture images of what is currently on <Mac Name>'s screen. Screen images can contain open documents, files, or private information, and will be sent outside SheepStation to <Client Name>."`
   - **Body (example for `observe_ui`):** `"This lets <Client Name> read open window titles, menus, button labels, and running application names on <Mac Name>. It does not share screen images."`
   - **Buttons:**
     - **"Deny"** (default focused / Escape): refuses this call (`-32003 consent-denied`) and optionally sets a short per-session cooldown so repeated retries do not spam prompts.
     - **"Allow This Session"**: grants `(client_id, vm_id, capability)` in memory only until the Mac stops/restarts or the app quits. Settings lists these grants too, marked "until the Mac stops", each with a button that revokes it. **Stop Control** ends `read_files` and `run_scripts` grants, which must then be given again; the other capabilities keep theirs and are held back by the pause. An answer given after the Mac stopped or restarted grants nothing, unless it is Always Allow.
     - **"Always Allow"**: persists `(client_id, vm_id, capability)` in the per-client grant record, revocable at any time in Settings. Not offered for `read_files` or `run_scripts`.

---

## 4. Data Leaving the App and Path Sanitization

- **User data warning:** `read_files` (the contents of any file on the Mac's own disks, such as mail or saved passwords), `run_scripts` (arbitrary AppleScript results and errors), `share_screen` (PNG frames) and `observe_ui` / `agent_verbs` (`UI_SNAPSHOT`, `census-v1`, `list Finder windows`) can carry user document names, dialog text, or screen pixels outside SheepStation to whichever external LLM/tool runs the MCP client. Consent prompts state explicitly that data leaves SheepStation and goes to `<Client Name>`.
- **Zero host paths in MCP replies:**
  - Engine RPCs such as `VOLUME_LIST` (37), `EXTFS_LIST_ROOTS` (71), and `SAVE_SNAPSHOT` (65) return host filesystem paths internally (`rpc_client.rs:125-171`, `main.rs` bundle paths).
  - The MCP serialization layer **strips/redacts all host paths** before returning any tool result or error message to an MCP client. **Exemptions:** the contents and names that `agent_read` and `agent_get_script_dictionary` return, and the script results and AppleScript error messages that `agent_run_script` returns, are passed on unchanged, because removing something that looks like a path would corrupt guest output, dictionary text, or script diagnostics. If a guest file, resource, or script reply holds a host path, the client sees it.
    - `get_vm_status` with `include: ["volumes"]` returns logical volume name, drive/unit label, read-only flag, mount state, and an opaque `volume_id` (hash/index); **never** `/Users/.../*.dsk`.
    - `get_vm_status` with `include: ["shared_folders"]` returns share `name`, `cnid`, `read_only`, `open_handles`, and opaque `root_id`; **never** host directory paths.
    - `save_snapshot` returns `snapshot_uuid`, `snapshot_digest`, and timestamp; **never** the host snapshot directory path.
    - Error messages scrubbed so `std::io::Error` / socket paths never leak host usernames or directory layouts.

---

## 5. Tool List v1, Capability Tiers, and Stale-Session Checks

Every v1 tool carries an explicit **trust tier** matching `#154` ("Layering" / "Capability tiers") and `#160` (`Host-observed read-only`, `Host-initiated guest query`, `Guest-cooperative`), its required consent capability, and whether it requires the C2 guest agent. In `tools/list`, every tool also exposes standard MCP `annotations` (`readOnlyHint`, `destructiveHint`, `idempotentHint`, `openWorldHint`) and a non-empty `description` on every parameter (including `#[cfg(feature = "mcp-dev-tools")]` dev tools). Every tool re-validates `(vm_id, engine_pid, session_id, frame_generation)` before and after execution; a Restart, display resize, or engine exit yields `"stale-session"`.

| MCP Tool Name | Inputs (summary) | Capability Tier | Consent Capability | Needs Guest Agent? | Underlying Engine / App Seam |
|---|---|---|---|---|---|
| `list_macs` | `{}` | Host-observed read-only | *(none: only lists VMs with MCP enabled & running/available, no host paths)* | No | App library metadata (sanitized: `vm_id`, `name`, `state`, `mcp_enabled`) |
| `ui_snapshot` | `{ vm_id, mode?: "plain" \| "foreground", scope?: "all" \| "front_window" }` | `plain`: Host-observed read-only; `foreground`: Host-initiated guest query | `observe_ui` | No | `RPC_METHOD_UI_SNAPSHOT` (17), returning `tier` label (`host-observed` or `host-initiated-query`). `scope: "front_window"` keeps the front window with its controls, and the menu names without items. `plain` reads memory whenever it is asked, so it can catch a background process: `frontApp` says which one it shows. `cmdKeyAmbiguous: true` is added to menu items that share a `cmdKey`; the snapshot cannot show Shift, Option or Control |
| `wait_for` | `{ vm_id, condition, window_title?, menu_title?, item_title?, submenu_item_title?, title?, x?, y?, width?, height?, since?, timeout_ms? }` | Host-initiated guest query for UI conditions, host-observed read-only for `frame_stable` | `observe_ui`, plus `share_screen` for `frame_stable` | No | Samples foreground UI or compares frames. Returns `met`, `elapsed_ms`, `samples` and `unreadable_samples`, without UI text, pixels or signatures. See [waits and verified gestures](#waits-and-verified-gestures) |
| `process_list` | `{ vm_id }` | Host-initiated guest query | `observe_ui` | No | `RPC_METHOD_UI_SNAPSHOT` (17) with `processes:"census-v1"` (`#157` B) |
| `get_vm_status` | `{ vm_id, include?: ["volumes" \| "shared_folders" \| "guest_agent"] }` | Host-observed read-only | `observe_ui` | No | `GET_VM_SLEEP` (61), `GET_SNAPSHOT_STATUS` (66), `GET_WINDOW_FRAME` (51), `GET_SEAMLESS` (68); `include` adds `VOLUME_LIST` (37) as `volumes` and `EXTFS_LIST_ROOTS` (71) as `shared_folders` (host paths stripped), and `GUEST_AGENT_REQUEST` (75) `agent_info` as `guest_agent`: `state` is `not-armed`, `absent`, `outdated` or `current`, and `outdated` and `absent` come with a `message`. For `absent` it is the engine's own text, the same that a request gets: a lost agent's says how to start it again. That part is `guest-cooperative`. If one of those fails, the call fails |
| `capture_frame` | `{ vm_id, x?, y?, width?, height?, max_width?, since? }` | Host-observed read-only | `share_screen` | No | `RPC_METHOD_CONSOLE_FRAME` (46) + `console_frame::capture_frame_to_png`, cropped to the validated guest rectangle if one is given (`#156` Step 2 contract). A rectangle needs all four values; naming only some is an error. See [scaled and unchanged captures](#scaled-and-unchanged-captures) |
| `input_pointer` | `{ vm_id, x, y, then? }` or `{ vm_id, button, down, then? }` | Host-observed action | `control_input` (with `then`, also `observe_ui` or `share_screen`) | No | `RPC_METHOD_INPUT_POINTER` (56) or `RPC_METHOD_INPUT_BUTTON` (57). It never does both, because it does not wait for the pointer to arrive |
| `input_key` | `{ vm_id, key? \| mac_keycode?, down, then? }` | Host-observed action | `control_input` (with `then`, also `observe_ui` or `share_screen`) | No | `RPC_METHOD_INPUT_KEY` (58) for a single named key or Mac virtual keycode (not a chord) |
| `type_text` | `{ vm_id, text, then? }` | Host-observed action | `control_input` (with `then`, also `observe_ui` or `share_screen`) | No | Sequence of `INPUT_KEY` (58) using `#156` Step 2 Mac keymap. Reports `chars_sent` on success, and both `chars_sent` and `total_chars` on mid-string interruption or post-loop `control_input` revocation |
| `converged_click` | `{ vm_id, x, y, button?, tolerance_px?, then? }` | Host-observed action | `control_input` (with `then`, also `observe_ui` or `share_screen`) | No | `INPUT_POINTER` (56) + `INPUT_CURSOR_POINT` (41) convergence + `INPUT_BUTTON` (57) (`#156` Step 2 fixture parity). If the reply to the press is lost, the button comes up in place: the tool reports an error, but the click may have worked |
| `input_gesture` | `{ vm_id, action?: "run" \| "cancel" \| "capabilities", steps?, path?, tolerance_px?, settle_ticks?, stall_timeout_ms?, wall_timeout_ms?, allow_held_end?, then? }` | Host-observed action | `control_input` (with `then`, also `observe_ui` or `share_screen`) | No | `RPC_METHOD_INPUT_GESTURE` (76): up to 128 steps of position, buttons and guest-tick dwell. An invalid plan is rejected before anything is pressed |
| `held_menu_select` | `{ vm_id, menu_title, item_title, submenu_item_title?, verify?, then? }` | Host-initiated guest query, then host-observed action | `control_input`; with `verify`, also `observe_ui`; with `then`, also `observe_ui` or `share_screen` | No | foreground `UI_SNAPSHOT` (17) `menuBar` + row found in a capture by `driver::menu` + held mouse sequence (`#156` Step 2 fixture parity); returns no UI text or screen content unless the caller requests a view with `then`. Snapshots are retried until 4 s have passed, also after the engine's `snapshot-timeout`, `snapshot-busy` or `guest-read-refused`, so a last slow one can take it to about 8 s; then `foreground-unqualified`. A Mac started without foreground snapshots uses plain ones, and two in a row must agree on the item. Refuses duplicate, separator and submenu-parent items before pressing. Whether the item is disabled is decided with the menu open, see [stale menu marks](#stale-menu-marks). `Application` names the application menu, whose title is an icon; its disabled items are refused before pressing. Closes the menu with `menu-not-visible` if the row is not on screen within 3 s. The drawn rows must match the snapshot's rows and separators, and the snapshot taken with the menu open must show the item in the same row. The tool cannot read names on screen, so in a submenu, which is not looked up again, an item swapped for another after the first snapshot would be chosen. With `submenu_item_title` or in `Application`, every refusal before the press reads the same, so that the names in a submenu or of running programs cannot be guessed. An item that is found opens the menu, which shows that it exists, as choosing it would. `submenu_item_title` makes `item_title` name the item that opens the submenu: the same hold goes on to that row, waits up to 3 s for the submenu, then moves along the parent row before going up or down inside it. Success reports `gesture: "sent"`, `effect: "unverified"`, unless `verify` is set |
| `select_popup` | `{ vm_id, choice, current_value?, window_title?, verify?, then? }` | Host-initiated guest query, then host-observed action | `control_input`; with `verify`, also `observe_ui`; with `then`, also `observe_ui` or `share_screen` | No | foreground `UI_SNAPSHOT` (17) `windows` + `driver::lookup` + row found in a capture + held mouse sequence. Needs `current_value` when the window has several pop-ups. Always makes the gesture, even if the choice is already selected, and holds the button for at least 1 s so that Mac OS does not take it for a click. The snapshot does not say whether a choice opens a submenu; choosing one that does has no effect |
| `click_control` | `{ vm_id, title, window_title?, verify?, then? }` | Host-initiated guest query, then host-observed action | `control_input`; with `verify`, also `observe_ui`; with `then`, also `observe_ui` or `share_screen` | No | foreground `UI_SNAPSHOT` (17) `windows` + `driver::lookup` + converged press and release at the control's centre, with the guest's cursor inside the control. Refuses a control whose centre is covered by another, such as a titled group box around a button |
| `pause_vm` / `resume_vm` | `pause_vm`: `{ vm_id, paused? }`; `resume_vm`: `{ vm_id }` | Host-observed lifecycle | `lifecycle` | No | `RPC_METHOD_SET_VM_SLEEP` (60) |
| `save_snapshot` | `{ vm_id, label? }` | Host-observed lifecycle | `lifecycle` | No | `RPC_METHOD_SAVE_SNAPSHOT` (65) (host path stripped); in-app MCP `save_snapshot` is also refused while OS 9.3 setup is unfinished (`vm::require_os93_snapshot_save`, `#432`) |
| `restart_vm` | `{ vm_id }` | Host-observed lifecycle | `lifecycle` | No | App lifecycle flow (current `main.rs` / planned `supervisor.rs` post-`#98` 4D: clean guest Restart; validates session before triggering, returns outcome, invalidates subsequent calls) |
| `shutdown_vm` | `{ vm_id }` | Host-observed lifecycle | `lifecycle` | No | App lifecycle flow (current `main.rs` / planned `supervisor.rs` post-`#98` 4D: `power` key / clean OS shutdown, never force-kill unless explicit separate action; validates session before triggering, returns outcome, invalidates subsequent calls) |
| `agent_open` | `{ vm_id, kind, target..., then? }` | Guest-cooperative | `agent_verbs` (with `then`, also `observe_ui` or `share_screen`) | **Yes (C2)** | `RPC_METHOD_GUEST_AGENT_REQUEST` (75), `verb: "open"`, tagged `trust: "guest-cooperative"`. An item on a disk that is ejected but still on the desktop gives `disk-ejected` |
| `agent_quit` | `{ vm_id, name \| creator, then? }` | Guest-cooperative | `agent_verbs` (with `then`, also `observe_ui` or `share_screen`) | **Yes (C2)** | `RPC_METHOD_GUEST_AGENT_REQUEST` (75), `verb: "quit"` (refuses Finder `'MACS'`), tagged `trust: "guest-cooperative"` |
| `agent_activate` | `{ vm_id, name \| creator, then? }` | Guest-cooperative | `agent_verbs` (with `then`, also `observe_ui` or `share_screen`) | **Yes (C2)** | `RPC_METHOD_GUEST_AGENT_REQUEST` (75), `verb: "activate"`, tagged `trust: "guest-cooperative"` |
| `agent_list_finder_windows` | `{ vm_id }` | Guest-cooperative | `agent_verbs` | **Yes (C2)** | `RPC_METHOD_GUEST_AGENT_REQUEST` (75), `verb: "list Finder windows"`, tagged `trust: "guest-cooperative"` |
| `agent_read` | `{ vm_id, path, fork?, offset?, limit?, encoding? }` | Guest-cooperative | `read_files` | **Yes (C2)** | `RPC_METHOD_GUEST_AGENT_REQUEST` (75), `verb: "read"`, tagged `trust: "guest-cooperative"`. Contents are the guest's own bytes, so host paths in them are not removed. Stop Control, Pause, the user's input, a withdrawn permission or a client that disconnects cancels the read and drops its result, also if it comes after the read and before the reply. Unknown arguments are refused. `encoding: "base64"` returns text as bytes too |
| `agent_get_script_dictionary` | `{ vm_id, path }` | Guest-cooperative | `read_files` | **Yes (C2)** | Ranged `agent_read` (`fork: "resource"`, `encoding: "base64"`) slicing the Resource Manager header, map, and `'aete'` / `'scsz'` ranges (up to the 4 MiB fork cap) instead of downloading the whole resource fork, paired with the pure-Rust `'aete'` / `'scsz'` decoder (`aete.rs`), tagged `trust: "guest-cooperative"`. Decodes an application's static AppleScript dictionary without launching it; checks `modified`, `total`, and `next_offset` across reads, keeps dictionary strings unscrubbed, and sets `dynamic_terminology: true` with a caveat `note` when `'scsz'` bit `0x8000` (`kAESupportsDynamicTerminology`) is set (even when `'aete'` is non-empty) |
| `agent_run_script` | `{ vm_id, script, timeout_ms? }` | Guest-cooperative | `run_scripts` | **Yes (C2)** | `RPC_METHOD_GUEST_AGENT_REQUEST` (75), `verb: "run_script"`, tagged `trust: "guest-cooperative"`. Pre-consent validates non-empty MacRoman `script` (`<= 16,384` bytes, no NUL), `timeout_ms` (`100`..`30,000`, default `10,000`), running VM, and armed agent; refused while a writable Shared Folder is mounted. Outputs (`<= 32 KiB`) and AppleScript error messages (`compile`/`run`/`display` stages) bypass host-path scrubbing. Stop Control, Pause, user input, withdrawn consent, or disconnect drops the reply while preserving `started: true` on post-reply errors. `the clipboard` returns `-619` cleanly in the `onlyBackground` agent |

*(Tool edge contracts: (1) `held_menu_select` requires `control_input` alone for internal menu-bar hit-testing and returns no UI text or screen content by default. See [waits and verified gestures](#waits-and-verified-gestures) for the extra permissions requested by `verify` and `then`. `select_popup` and `click_control` follow the same rule, and give every missing, ambiguous, disabled, hidden or background target the one reason `target-unavailable` with the same message, so that `control_input` cannot be used to ask what is on screen. A successful action still confirms that its target was there. Both act only on the active front window, need the snapshot's own screen size, and look the target up again just before pressing. All three compare names in one way, defined in `driver::lookup`: leading NULs, surrounding spaces and ASCII case are ignored, three dots equal the ellipsis character, the whole name must match, and two matches are a refusal. (2) `restart_vm` and `shutdown_vm` validate session identity `(vm_id, engine_pid, session_id)` **before** triggering the lifecycle action and return their completion outcome cleanly instead of self-failing with `stale-session`, while invalidating the session so all subsequent calls fail with `-32004 stale-session` until the client reconnects (restarting `mcp-stdio-bridge`). (3) For all other tools, if `engine_pid` changes, `vm_id` stops, display dimensions `width`/`height` or `generation` change mid-gesture, or `GET_SNAPSHOT_STATUS` reports a restore transition, the current call fails cleanly with `-32004 stale-session`.)*

### Keeping the API small

[#343](https://github.com/khawkins98/SheepStation/issues/343) set these rules for new work. Follow them in order:

1. **Add an option to an existing tool** when the permission and the kind of target stay the same. `verify` on the gesture tools and `include` on `get_vm_status` are examples.
2. **Add an MCP tool** only for a different permission or a different kind of target. An option must never change which permission a tool needs without asking for both, as `verify` does.
3. **Add an engine RPC** only when snapshots, frames and input cannot do the job. An RPC observes the Mac or sends input. It holds no policy about menus, names or consent.
4. **Put a decision about the UI in `driver/`**, as a pure function, so that MCP and the Python harness share it.
5. **Use the one Guest Agent channel** (`GUEST_AGENT_REQUEST`, 75) for anything that needs code inside the Mac. Do not add a second route.

A tool stays if removing it would lose an ability. `input_pointer` stays beside `input_gesture`: a gesture ends with an error if the Mac does not report the pointer arriving, and it cannot release a button that an earlier gesture left down.

### What is shared, and what is not

The harness and MCP share a decision when both need the same answer. Everything else has one owner, or is written twice for the reason given here. Checked against the public functions of each module and their callers on 2026-12-30.

| Harness module | State | Why |
|---|---|---|
| `menus.py`: finding a drawn row in menus, submenus and pop-ups | **Shared**, in `driver::menu` | |
| `menus.py`: choosing the item by name; `uidump.py`: windows and controls by name | Twice, shared contract cases | The harness's query also serves its assertions and may return an item that cannot be clicked. MCP must refuse anything it cannot prove. |
| `waits.py`; `driver.py` waits | Twice, shared contract cases for windows | The harness's waits carry guards, failure bundles and process checks. MCP's carry consent, pause and session checks. |
| `driver.py`, `failure_bundle.py`, `guards.py` | Tests only | Evidence and failure reports. |
| `finder.py` | Tests only | It types to select and presses Command-O. MCP asks the Guest Agent instead, which needs no selection. |
| `file_dialog.py` | Tests only | MCP works the same dialogs with its general tools, see below. The module mostly holds timing and evidence rules. |
| `guest-ui-snapshot.ts` (packaged-app test) | Tests only | A small second copy of the Finder focus check. It guards that test's own Finder opens, and takes injected bad snapshots to prove it refuses them. It calls Python to validate who owns the screen. |

Consent, audit, redaction and pausing for the user stay in `mcp/`, above the shared code. Tests never go through them, and the shared code cannot skip them because it does no I/O.

The evidence that an action worked stays outside the shared code as well: a test looks at the state the action should have changed. `make -C SheepShaver e2e-mcp-live SYSTEM=<installed 9.2.2 disk>` does this for MCP itself. MCP acts on a private clone, while UI snapshots taken without it, the boot log and the file on the stopped disk decide the result. With `E2E_MCP_ARGS="--drop <step>"` one action is left out and the run must fail.

### Opening things and working dialogs

No tool is specific to the Finder or to file dialogs. Checked live on Mac OS 9.2.2 (v02.28):

- **Open a disk, folder, document or app by path:** `agent_open` with `kind: "doc"`, `hfs_path` and no app. A disk is `Name:`. The Finder does the opening, and the app comes to the front. The Guest Agent from Guest Tools 15 or earlier (`outdated` in `get_vm_status`) leaves the Finder in front: follow with `agent_activate`, or run Setup Agent from the current disc. This needs the Guest Agent and `agent_verbs`.
- **Without the Guest Agent:** `type_text` the first letters of the name, then `held_menu_select` File > Open, then `wait_for` the window. Nothing reports which icon is selected, so check the window.
- **Save:** choose Save As, `wait_for` `control_actionable` `Save`, `type_text` the name, `click_control` `Save`. A `Replace` button appears if the name is taken. `Desktop` is dimmed when the dialog is already there.
- **Open:** choose Open, `type_text` the name, `click_control` `Open`, then `wait_for` the window.
- **Unsaved changes:** `click_control` `Don’t Save`, with the curly apostrophe that the snapshot shows.
- **Switch to another program:** `held_menu_select` with `menu_title: "Application"` and the program's name. This needs no Guest Agent.

When the engine stops reading a window's controls early, at its limit of 255 or at a broken list, the snapshot has `itemsIncomplete: true`. `click_control` and `select_popup` refuse there, because the name could also belong to a control that is missing from the list.

### Stale menu marks

Many applications update which items are enabled only when a menu opens or a Command key is pressed. In SimpleText, Save stays marked disabled after typing until the File menu is opened. So a snapshot's `enabled` is a hint, in both directions.

`held_menu_select` opens the menu, waits until it is drawn, and reads the menus again before it moves to the item. Checked live on 9.2.2 (v02.28): while a menu is held open, a plain snapshot answers in 0.1 to 0.6 s and shows the new marks, and a foreground one always times out, because the application is inside `MenuSelect`. No other application gets a turn meanwhile; `frontApp` must still be the one from the first snapshot. If the item is disabled then, or is no longer in that row, the menu is closed over its title and nothing is chosen. If nothing could be read for 1.5 s, the first snapshot's mark decides. A submenu that appears on the item only now is no refusal: Apple Menu Options adds them to the folders in the Apple menu as it opens, and choosing the folder opens it.

These still go by the first snapshot:

- Submenu items and the items that open them, and the application menu. Opening a menu only for names that exist would tell a client without `observe_ui` which do. Mac OS keeps the application menu's marks current.
- `wait_for` `menu_ready`. It only observes, so it opens no menu: `met: false` does not prove that the item cannot be chosen.
- The Python harness's `menus.py`. Its snapshots are answered only when the guest is idle, so it cannot look again with the menu open. It refuses with an error, so a test stops there and does not pass wrongly. Before it presses a command key instead of using the menu, it counts items marked disabled too, so that Save As cannot turn into Save.

### Waits and verified gestures

`driver::observe` decides what the snapshots mean, and `waits` in `ui-lookup-contract-v1` holds its window rules to those of `uidump.py`. `mcp/waits.rs` takes the snapshots.

**`wait_for`** takes one `condition`. All conditions require **Observe UI structure**.

| Condition | Parameters | Met when |
|---|---|---|
| `window_present` | `window_title` | a visible window has that title |
| `window_absent` | `window_title` | no visible window has that title in two consecutive good samples |
| `menu_ready` | `menu_title`, `item_title`, `submenu_item_title?` | the item is there and marked enabled, see [stale menu marks](#stale-menu-marks) |
| `control_actionable` | `title`, `window_title?` | `click_control` would accept the control |
| `frame_stable` | optional `x`, `y`, `width`, `height` as a group, optional `since` | three consecutive fresh captures of the same area have identical pixels and differ from `since` if supplied |

**Visual waits** also require **Share screen content**. They use the same per-Mac lease and indicator as `capture_frame`. No permission to send input is needed.

- Omit the rectangle for the full display. To exclude a blinking caret or a clock, supply all four coordinates in guest pixels. The server reads the guest screen size for this conversion. If the guest is busy, the sample counts as unreadable and the three-frame count starts over. A stale session, a resize during the wait or a repeated frame sequence ends the call with an error.
- Use `since` only when a change is expected. Pass a `capture_frame` signature from the same rectangle and screen size, or the `follow_up.signature` of a full-screen screenshot for a full-screen wait. Signatures cover the original pixels even if the image was scaled. A return to that baseline resets the count.
- The server leaves at least 250 ms between captures. This measures equality at the sampling times. A blank window can stay blank and an animation can change between samples. Inspect a subsequent capture to confirm the content you need.

**Foreground UI waits** use the following rules.

- **Scope.** Only the front application's windows are listed. A window also counts as absent once another application is in front.
- **Good samples.** A sample must be `QUALIFIED` as the front application's, have a nonce different from the last one and guest ticks that did not go back. Anything else counts in `unreadable_samples` and restarts the absence count. So does an empty window list, as in the Python driver, so closing the only window of an application that then lists none is never reported as absent.
- **Foreground snapshots are required.** On a Mac started before automation was allowed, it fails with `foreground-unqualified`. A plain snapshot can show a background process, which would look like a window that closed.

**Timing and interruptions** apply to every wait.

- **Time.** `timeout_ms` defaults to 10000 and accepts 0 through 30000. A positive timeout returns `met: false` if there is no match in time. A sample finishing after the deadline cannot establish a match. An in-progress request may finish several seconds later. Zero requests one check, including any confirmation samples. That takes up to two snapshots for `window_absent` or three captures for `frame_stable` and stops on the first mismatch.
- **Interruptions.** Before and after each sample it checks the connection, token, grant, manual pause and session, and ends with the usual error. A snapshot already under way is not cut short. The user's own mouse and keyboard do not end a wait.
- **Other work.** A wait runs inline on its connection, which answers nothing else until it ends. Other connections carry on. Foreground UI waits take no control lease. A visual wait can return `control-busy` if another client holds the Mac.

**`verify: true`** on `held_menu_select`, `select_popup` and `click_control` asks for `control_input` and then `observe_ui` before any input. If either is refused, or `observe_ui` is withdrawn before the press, nothing is pressed. After the gesture it compares snapshots for up to 3 s with the one taken before the press:

| `effect` | `evidence` | Meaning |
|---|---|---|
| `observed` | `choice-selected` | the pop-up now shows the choice, and did not before |
| `observed` | `value-changed` | the clicked control's own value changed, as a checkbox's does |
| `not-observed` | `selection-unchanged`, `other-choice-selected`, `value-unchanged` | it could be read, and does not show the change |
| `unknown` | `already-selected` | the choice or radio button was already on, so there was no change to see |
| `unknown` | `front-window-changed`, `target-not-found` | something changed, but nothing ties it to the gesture |
| `unknown` | `no-change-seen` | a menu item or push button with no visible result |
| `unknown` | `ui-unreadable`, `interrupted` | no good last sample; or a pause, the user's own input, a withdrawn permission or a session change |

Menu items and push buttons are always `unknown`: windows also open and close by themselves, so a change is a hint and not proof that the command worked. Once the button-up has been sent, trouble is reported as `gesture: "sent"`, `effect: "unknown"` and not as an error, because a client would retry an error. That includes a lost reply to the button-up itself, which is no error without `verify` either (`effect: "unverified"`). Without `verify`, consent and replies are unchanged.

**Post-action views.** Set `then` to `"front_state"`, `"screenshot"` or `"none"` (the default) on `input_pointer`, `input_key`, `type_text`, `converged_click`, `held_menu_select`, `select_popup`, `click_control`, `input_gesture`, `agent_open`, `agent_quit` or `agent_activate`. Scripts return their own value, so `agent_run_script` omits this option. The server requests `observe_ui` for the front window or `share_screen` for a screenshot before acting. A call that also uses `verify: true` requests `observe_ui` only once.

- `then: "front_state"` returns a foreground snapshot of the front window in `structuredContent.follow_up.snapshot`. It retries transient `snapshot-timeout`, `snapshot-busy`, `guest-read-refused`, or non-`disabled` unqualified foreground frames for up to 1 s and fails immediately when foreground snapshots are `disabled` (an in-flight foreground `ui_snapshot` can take up to 3.5 s in the engine, with a 5 s RPC timeout, before returning). Manual Pause stops retries with `paused-by-user`.
- `then: "screenshot"` appends a PNG (up to 1024 px wide) as an image block in `content`. Its metadata, including `signature`, is in `structuredContent.follow_up`.
- A successful view carries the `content_trust` warning. If the view fails after the action succeeded, the reply keeps the action result and reports `follow_up.ok: false`. Check the current UI before sending any more input.

**A window can appear before it finishes drawing.** In an exploratory session on a private 9.2.2-based disk with `mcp_guest.py` (v02.28, guest-controlled VM), choosing Apple > About This Computer with `verify: true` and `then: "screenshot"` returned `gesture: "sent"`, `effect: "unknown"`, `evidence: "front-window-changed"` and `follow_up.ok: true`. The window had a title and a blank interior. The next capture showed the artwork and version.

Send the command once. Use `window_present` if you still need to confirm the title. If you saw a blank window, pass its screenshot signature as `since` to `frame_stable`. If it may have already finished drawing, omit `since`. For example, with a private test Mac running in `mcp_guest.py`, use the following calls to check the artwork area on a 640 by 480 display.

```sh
python3 SheepStation/tools/mcp_guest.py call wait_for condition=frame_stable x=110 y=55 width=390 height=80
python3 SheepStation/tools/mcp_guest.py call capture_frame
```

Check `met` and inspect the captured artwork and version. A timeout or `effect: "unknown"` alone is no reason to repeat a command.

**After typing**, `chars_sent` counts characters whose last key-down was sent. Check the destination before retrying interrupted input. For example, the [live MCP test](../../SheepShaver/e2e/run_mcp_live_922.py) checks the filename in SimpleText's Save dialog and reads the saved text from the disk after shutdown.

### Scaled and unchanged captures

- **Cropped captures** need the guest screen size to map the rectangle. If it is unavailable, retry the capture later. A full-screen capture still works without it.
- **`signature`** is in every capture reply: a SHA-256 of the full-size, full-colour pixels, the frame size and the captured rectangle, taken before scaling. The frame counters are left out, because they move even when nothing on screen does.
- **`since`** takes an earlier `signature`. If it still matches, the reply has `unchanged: true` and no image, whatever `max_width` is. The comparison runs only after consent, pause and session checks, so a refused or stale capture says nothing about the pixels. The server keeps no signatures.
- **`max_width`** (1 to 4096) shrinks the PNG and never enlarges it. `width` and `height` stay the full captured size; `image_width` and `image_height` give the returned size. Input tools still take guest coordinates: `guest_x = guest_rect.x + (image_x + 0.5) * guest_rect.width / image_width`, rounded down, and likewise for `y`. `guest_rect` is left out if the Mac did not report its screen size, because a guess could send a click to the wrong place.

---

## 6. Abuse Cases and Mitigations

| Abuse case | Mitigation |
|---|---|
| **Paired client driving destructive guest actions** | Destructive actions are blocked by three layers: (1) `lifecycle` consent is separate from `observe_ui`, `share_screen`, and `control_input`; (2) `agent_verbs` allows four verbs only (`quit` refuses Finder `'MACS'`), `read_files` only reads local HFS/HFS Plus disks, and `run_scripts` requires separate session-only consent, bounded time/size (`10 s`/`30 s`, `16 KB`/`32 KB`), and zero writable Shared Folders (no raw Apple Event passthrough, no host-disk erase/format/VM-delete tools). |
| **Prompt fatigue (spamming consent requests)** | Only one consent prompt per `(client_id, vm_id, capability)` may be active at a time; concurrent calls for the same ungranted capability queue behind that single prompt or fail with `consent-pending`. Clicking **"Deny"** starts a per-session cooldown (e.g., 30 s, or `"Deny for This Session"` option) so a client loop cannot repeatedly modal-spam the user. |
| **Local process on the Mac replaying a stolen token** | (1) Token file / Keychain item and `mcp.sock` are `0600` inside `0700` dirs (`uid == geteuid()` enforced at `accept()`). (2) Any active control displays the visible indicator in the running Mac window (§7), so unexpected automation is immediately visible. (3) One-click **"Revoke"** or disabling MCP terminates live sessions at once. |
| **Browser page reaching a loopback port** | Eliminated in v1 because **no HTTP/TCP listener exists** (Unix domain sockets cannot be reached by browser `fetch`/WebSocket/img tags). If loopback HTTP is ever added later, §1.3 enforces strict `Origin` rejection, `OPTIONS` refusal, `Bearer` auth, and `127.0.0.1`-only bind. |
| **Second MCP client racing the user's own input (or another client)** | Single-writer **input control lease** per Mac: at most one MCP client holds active control at a time (a second client receives `control-busy`), and **physical user input always wins or pauses the client** (§7). |

---

## 7. Interaction with the User

1. **Visible active-control indicator in the running Mac window:**
   - Whenever any MCP client holds an active session with `control_input`, `agent_verbs`, `read_files`, `run_scripts`, or `share_screen` granted on a running Mac, SheepStation renders a clear, persistent indicator in the running Mac's `SheepStation Machine.app` window chrome (e.g., `[Remote Control: <Client Name>]` banner/badge) **and** a matching badge + **"Stop Control"** button on the Mac's card in the main SheepStation window.
   - **Window-chrome RPC verification:** Although `RPC_METHOD_SET_WINDOW_TITLE` (`49`) and `RPC_METHOD_SYNC_CHROME` (`54`) exist in `shared/Unix/rpc.h` (and `tools/rpc_schema.json`), `SSManagedChromeController` does not currently carry an MCP remote-control banner/indicator field. Wave 4 (`#161` D2 / `#162` D3) will therefore either verify and extend the `RPC_METHOD_SYNC_CHROME` contract or add a dedicated window-chrome indicator RPC (e.g., `RPC_METHOD_SET_MCP_CONTROL_BANNER`) through `tools/rpc_schema.json` + `tools/rpc_schema_gen.py` (never hand-coding an RPC method ID).
2. **User input always wins or pauses the client:**
   - Physical mouse motion/clicks or keyboard presses in `SheepStation Machine.app` (observed via `SDL3` input events in `video_sdl3.cpp`, delivered over `RPC_METHOD_SUBSCRIBE_EVENTS` (48) via a new coalesced `ConsoleEvent::UserInputObserved { seq }` event added in `#161` D2 so high-rate pointer motion does not flood `ns_rpc_event_queue`) **immediately pause** MCP input/agent dispatch for that Mac (moving the active control lease into `PausedByUser` state).
   - **Typing and disconnects.** Keep stdin open until the `type_text` response arrives, even for one-shot clients. Closing the input stream signals cancellation between key events. A backend call already underway may finish before the server attempts to release held keys.
   - **Clean release on interruption:** If `PausedByUser` or `stale-session` interrupts an in-progress multi-step gesture (`converged_click`, `held_menu_select`, `select_popup`, `click_control`, `type_text`), the gesture executor tracks any MCP-pressed mouse buttons and modifier/character keys and immediately issues compensating `INPUT_BUTTON(..., down=false)` / `INPUT_KEY(..., down=false)` releases (whenever the engine session is still alive) before returning `-32005 paused-by-user` or `-32004 stale-session`, so no stuck button or modifier key is ever left down in the guest. A held menu also has a **release point**, its title: an error, Stop, Pause, revocation or physical input moves the pointer there for up to 300 ms before the button comes up, so an interrupted drag closes the menu instead of choosing the item under the pointer. For `select_popup` and `click_control` it is the menu bar straight above the control: outside the pop-up and the control, where a release chooses nothing, and both tools refuse when there is no such place. The point applies from before the button goes down, also when the reply to that call is lost. If the display changed or the guest does not follow in time, the button still comes up where the pointer is. Until the button is up, other calls that need the control lease, screenshots included, wait for up to 4 s and are then refused with `control-busy`. That goes for the same client's other connections too.
   - While paused by user input, any MCP `control_input`, `agent_verbs`, `read_files`, or `run_scripts` call returns `-32005 paused-by-user` (`"User is interacting with the Mac; automation paused"`).
   - Automation resumes only after a configurable quiet window (e.g., 5 s after last user input) or an explicit **"Resume"** click by the user in the indicator banner.
   - **State outlives the client.** Pause and last-input state belong to the Mac, not to the client's control lease, so disconnecting and reconnecting does not clear them. A manual pause ends only on **Resume** or when the run ends; it survives an in-place guest Restart.
   - **Stop Control** ends the lease and leaves the Mac manually paused until the user clicks **Resume**. It also ends permission to read files and run AppleScript.
   - **Manual pause covers more.** While **Pause** or **Stop Control** is in force, `share_screen` and `lifecycle` calls are also refused with `-32005 paused-by-user`, and no client can take the control lease. `observe_ui` tools and `list_macs` stay available, except `wait_for`, which is refused or ends: a wait is work in progress, not a single look. The automatic pause after physical input holds back only `control_input`, `agent_verbs`, `read_files`, and `run_scripts`.
   - **No input without an observer.** If the app is not receiving console events for the Mac, it cannot see the user's input, so `control_input`, `agent_verbs`, `read_files`, and `run_scripts` calls are refused with the retryable reason `input-observer-unavailable`. The app resubscribes until the run ends.
   - `RPC_METHOD_INPUT_LOCKOUT` (11) must **never** be used by MCP to lock out the local physical user.

---

## 8. Audit Record Schema and Retention

Every MCP tool call, including **every refusal** (unpaired, revoked, wrong token, consent denied, stale session, paused by user, agent refused, rate limited), writes one append-only audit record through the core's `AuditSink` before returning to the caller.

### 8.1 Record schema (JSON Lines, `mcp/audit.jsonl`, mode `0600`)

```json
{
  "seq": 42,
  "timestamp_utc": "2026-12-21T23:15:04.123Z",
  "client_id": "a9c1...e4",
  "client_name": "Claude Desktop",
  "vm_id": "mac-922-main",
  "vm_name": "Mac OS 9.2.2",
  "tool": "agent_open",
  "tier": "guest-cooperative",
  "capability": "agent_verbs",
  "args_summary": "{\"kind\":\"app\",\"name\":\"SimpleText\"}",
  "outcome": "ok",
  "reason": null,
  "duration_ms": 48
}
```

- **Redaction rules:** `args_summary` is truncated to 256 bytes, never logs tokens or secrets, never logs pixel buffers, and never logs host filesystem paths. Any argument whose name contains `key`, `text` or `char` is redacted, so typed text cannot be rebuilt from key events. Names containing `script`, `source`, `content`, `data` or `body`, and capture signatures (`since`), are redacted too. The names of controls, windows, pop-up choices and submenu items given to `click_control`, `select_popup` and `held_menu_select` are logged as `<redacted>`; menu and top-level item titles are kept. `wait_for` logs its condition and timeout and redacts every name, menu titles included. Visual waits record `observe_ui+share_screen` and omit the rectangle and `since` signature. A call with `verify` records `control_input+observe_ui` as its capability, and calls using `then` similarly record the combined capability (`+observe_ui` or `+share_screen`) while logging only the `then` enum value (`"none"`, `"front_state"`, or `"screenshot"`) in `args_summary` without typed text or private window/control names. `agent_read` logs its path, fork, offset, limit and encoding, and `agent_get_script_dictionary` logs only `vm_id` and `path`, never contents, decoded dictionaries, or unknown arguments. `agent_run_script` uses a fixed allowlist logging only `vm_id`, `timeout_ms` (if provided), and `script_bytes`, never script source, results, or AppleScript error text (neither in `args_summary` nor in `reason`). Every recorded field, including the tool name and `vm_id`, is length-limited and scrubbed.
- **Persistence & retention:** Stored in `~/Library/Application Support/SheepStation/mcp/audit.jsonl` (`0600`), surviving app restarts. Bounded rotation: rotate at `10 MiB` (keeping 1 rotated archive `audit.1.jsonl`, max ~20 MiB total on disk) and prune entries older than `30 days` on startup.
- **App UI (`#162` D3):** Viewable in Settings -> Automation (MCP) -> Audit Log with filters by `client_id` and `vm_id`, a **"Clear Log"** button, and **"Export as Text..."** (writing sanitized readable lines via NSSavePanel).

---

## 9. Revocation Semantics

Revocation is synchronous and immediate across three levels:

1. **Revoke one client:** Deletes the client's `token_sha256` and grants from `clients.json`, closes all open `UnixStream` connections authenticated as that `client_id` immediately, cancels any pending consent prompt for that client, and writes an audit entry (`tool: "session.revoked"`). Any subsequent call with that token fails immediately with `-32001 unauthorized`.
   Revoking a **single capability** instead stops work in progress that uses it at the next step with `consent-revoked`, releases held input, and withholds results not yet returned; the client stays paired.
2. **Revoke all clients:** Clears all paired clients and persistent grants, closes every active MCP socket connection immediately, and writes an audit entry.
3. **Turn off per-Mac `"Allow automation (MCP)"` switch:**
   - Immediately closes every active MCP session bound to that `vm_id` and clears its session grants.
   - If no other Mac in the library has `"Allow automation (MCP)"` enabled, the MCP socket listener shuts down and **unlinks `mcp.sock` and `endpoint` from disk**.
   - Updates `VmProfile.allow_mcp_automation = false` so the next launch of that Mac will omit `NS_GUEST_AGENT_ARM` / `NS_GUEST_AGENT_NONCE` (disarming the C2 agent channel; if currently running, host-side `agent_verbs` calls are immediately refused at the app MCP layer).
4. **Turn ON per-Mac `"Allow automation (MCP)"` switch while that Mac is already running (Settings UI notice):**
   - Because `NS_GUEST_AGENT_ARM` and `NS_GUEST_AGENT_NONCE` are immutable launch-time `MachineConfig` variables, toggling `"Allow automation (MCP)"` ON for an already-running Mac starts/enables the host-side MCP tools immediately, while the Settings UI informs the user that **host-side MCP tools activate immediately, whereas Guest Agent verbs (C2) require Shut Down and Start** (a Restart keeps the same emulator process; foreground `ui_snapshot` detail and `process_list` are launch-time settings too).

---

## 10. Dev-Only Tool Exclusion, Packaging Check, and Q3 JSON-RPC Choice

### 10.1 Non-default compile-time Cargo feature (`mcp-dev-tools`)

Dev-only inspection/mutation RPCs (`READ_MEMORY` 15, `DUMP_REGISTERS` 16, `MEM_SEARCH` 23, `MEM_READ_JSON` 24, `RUNTIME_PC_PROBE` 43, `CPU_STATE_SNAPSHOT` 44, `SET_PREF` 10, profiler methods `18..22, 25..26`) are **never** part of the shipping MCP tool registry:

- `SheepStation/core/Cargo.toml` defines `mcp-dev-tools`. The app forwards the feature to core. It remains **off** by default and in release builds.
- In `SheepStation/core/src/mcp/`, all dev-only tool registrations, dispatch arms, and name constants sit behind `#[cfg(feature = "mcp-dev-tools")]`.
- When `mcp-dev-tools` is disabled (release builds), those tool names and handlers **do not compile into the binary at all** (a runtime switch cannot re-enable a missing symbol).

### 10.2 `package-release.py --verify` enforcement

Extend `SheepStation/tools/package-release.py` (following the existing `NS_UNCLASSIC_KIT` binary marker check in `app_dependency_problems()` at `package-release.py:2998-3004`) to enforce all of:
1. **Dev-only MCP symbol/name ban:** Scan `Contents/MacOS/SheepStation` and `Contents/MacOS/mcp-stdio-bridge` and fail if any dev-only MCP tool name or feature marker (e.g., `b"mcp_dev_read_memory"`, `b"mcp_dev_dump_registers"`, `b"mcp_dev_mem_search"`, `b"mcp_dev_set_pref"`, `b"NS_MCP_DEV_TOOLS"`) appears in the shipped Mach-O bytes.
2. **Bridge bundled & signed:** Verify `Contents/MacOS/mcp-stdio-bridge` is present, executable, Mach-O `minos <= 26.2`, ad-hoc signed (`codesign --verify`), and has zero `/opt/homebrew` or `/usr/local` dylib references.
3. **Headless binary excluded:** Verify `mcp-headless` is **not** present anywhere inside `SheepStation.app/Contents/`.
4. **Licence closure:** `gplv2_licence_problems` and `app_dependency_problems` continue to verify Cargo.lock/binary crates against `Contents/Resources/Licenses/` (no `tokio` or non-GPLv2-compatible dependencies).

Test coverage in `SheepStation/test/test_package_release.py` must include both positive control (clean release app passes) and negative control (a test binary containing a dev-only MCP symbol or bundled `mcp-headless` fails `--verify`).

### 10.3 Hand-written JSON-RPC 2.0 over `serde_json` (Q3)

The MCP server speaks standard MCP over JSON-RPC 2.0 (`initialize`, `notifications/initialized`, `ping`, `tools/list`, `tools/call`) using synchronous `std::os::unix::net::{UnixListener, UnixStream}` + scoped worker threads and `serde` / `serde_json` already in `SheepStation/src-tauri/Cargo.toml:16-17`. Zero new network or async runtime crates are added.

---

## 11. Headless Dev/CI Binary (`mcp-headless`) Console Ownership

In shipping `SheepStation.app`, `console_owner_pid()` (`SheepStation/src-tauri/src/main.rs:533-539`) returns `std::process::id()`, and `--console-owner-pid` is restricted to `#[cfg(feature = "ui-test")]` parent/grandparent custody (`check_console_owner_pid` at `main.rs:589-597`). That shipping invariant must **not** be widened.

`mcp-headless` (compiled as a separate dev/CI Cargo binary target, excluded from `.app` bundles) obtains console ownership for a slot session cleanly in one of two ways without modifying the shipping app's ownership rule:

1. **Direct launch custody (primary):** `mcp-headless` spawns the slot session (`SheepShaver` / `ss-slot-boot.sh` under a valid slot lease) itself and publishes `NS_CONSOLE_OWNER_PID=<mcp_headless_pid>` directly in the child engine environment, identical to `SheepShaver/e2e/sse2e/session.py:1713` (`extra_env.setdefault("NS_CONSOLE_OWNER_PID", str(os.getpid()))`). Because `mcp-headless` is the direct parent/launcher of that slot's `SheepShaver`, `rpc_server.cpp:119-125` authenticates `mcp-headless` via `LOCAL_PEERPID` / `SO_PEERCRED` with zero weakening of `NS_CONSOLE_OWNER_PID`.
2. **Pre-launched dev slot owned by a caller wrapper:** If a developer/CI wrapper launches `SheepShaver` and spawns `mcp-headless` as its child/service, the wrapper sets `NS_CONSOLE_OWNER_PID=<mcp_headless_pid>` (or `mcp-headless` wraps the launch via `exec` / slot wrapper so its own PID is the registered owner).
3. **Never a shipping bypass:** Neither `SheepShaver` (`rpc_server.cpp`) nor `SheepStation.app` (`main.rs`) adds any fallback allowing an unowned external PID to claim `CONSOLE_FRAME` or `INPUT_*` RPCs.
