# Wave 5 Live Paired-Client MCP + C2 Guest-Agent Receipt (#161 D2)

- **Branch:** `rc4/w5-mcp-agent-wireup` (branched off `rc4-wave-4` at `a1acf4dd`)
- **Platform / ROM / Profile:** `Mac OS 9.2.2` (`[SYSV] osVersion=0x0922 (9.2.2)`) x `v02.28` (`newworld-native-product-v0228`, `NS_CONSOLE_MANAGED=1`, `NS_SDL_HIDE_WINDOW=1`, `NS_SHEEPSTATION_DISPLAY=1`, `NS_DYNAMIC_RESIZE=1`, `NS_UI_AUTH=1`, `NS_UI_FOREGROUND_SNAPSHOT=1`, `NS_UI_PROCESS_CENSUS=1`, `NS_UI_PROCESS_CENSUS_GUEST_FULL=1`)
- **VM Policy / State:** `vm-on(guest-controlled, started)` (`[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/256MiB) (#1897, #3451)`)
- **Private Medium:** Private per-run `cp -c` clone of `disk-apps-922` (`macos922-productivity-photoshop701-appleworks62.dsk`) + generated `SheepShaver/build/guest-tools/sheepstation-guest-tools.img` (`disc_version: 14`, containing `Setup Agent` `APPL/NSGT` and `SheepStation Agent` `APPL/NSGA`)
- **Transport Pairing:** Real shipping `mcp-stdio-bridge` <-> `mcp-headless` over Unix domain socket (`mcp.sock`) with transparent `ssmcp_v1_*` auth token handshake, plus an explicit second `mcp-headless` client launched without `--arm-agent` against the live VM directory for the unarmed refusal control
- **Retained Live Witness Packet:** `/Users/Shared/macemu/dumps/2026-12-22-w5-mcp-live/` (`live-results.json`, `mcp/audit.jsonl`, `mcp_unarmed/audit.jsonl`, `ui_snapshots/{01_plain,02_foreground}.json`, `capture_region.png`, `desktop_before_gt.png`, and `slots/20261222-213447.68409/{boot.log,host-conditions,launch,lease.snapshot,prefs,verdict}`)

---

## 1. Boot Identity, 3-Part Verdict & Host Witness (`20261222-213447.68409`)

| Field | Exact Observed Value |
|---|---|
| **ROM x VM policy/state x medium** | `v02.28` (`rom=v02.28`, `architecture=coherent`, `xlate=requested`) x `vm-on(guest-controlled, started)` x private `disk-apps-922` clone |
| **`exact_lease_identity()` / `emu_pid`** | `1797971687:20261222-213447.68409` (`emu_pid=68656`, slot 0 under `ns-host-lease shared`) |
| **Desktop Ready** | `[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=1717 (28.6s)` (`[READY-WALL] process_wall=26.9s`) |
| **Top-level Verdict** | `PASS` (retained slot `verdict`: `schema=ss-slot-verdict/1`, `verdict=NONE`, `exit=0`; zero `DSErrCode` transitions and clean shutdown) |
| **`shutdown=...`** | `clean` (`held_menu_select("Special", "Shut Down")` -> `[NVRAM] saved at guest POWERDOWN (PRAM settings preserved)`, `[CUDA] authentic guest POWERDOWN acknowledged; Shutdown complete.`, `exit=0`) |
| **`dserr=...` / `[$AF0]`** | `0000` (`ui_dserr_codes` readable `0x00000af0` = `"0000"` across all `ui_snapshot` samples; `[UI-AUTH]`: init `0000 -> ffff` at `t_ms=1612`, settled `ffff -> 0000` at `t_ms=21143`, `first_error_stored=0` across 503 samples) |
| **`ss-fastpath.py` State** | `JIT-FASTPATH LIVE` (`probe hits: 1,134,544,005`, `observer-mask misses: 9,997,204`, `0 heartbeat check(s) found it OFF`) |

---

## 2. End-to-End MCP JSON-RPC 2.0 & C2 Guest-Agent Receipts

All calls executed over actual MCP JSON-RPC 2.0 (`protocolVersion: "2024-11-05"`, `serverInfo: SheepStation 1.0.0`, `23` tools listed):

1. **Host-observed & Foreground Introspection (`ui_snapshot`):**
   - `ui_snapshot(mode="plain")` returned `tier: "host-observed"`, `dserrCode.valueHex: "0000"`, `sysVersion: "9.2.2"`, `screen: 640x480x32`.
   - `ui_snapshot(mode="foreground")` returned `tier: "host-initiated-query"`, `uiOwnership.status: "QUALIFIED"`, `uiOwnership.reason: "stable-foreground"`, `uiOwnership.process.name: "Finder"`.
2. **Pre-Install C2 Check (`agent-absent`):**
   - `agent_list_finder_windows(vm_id="mac-922-live")` returned JSON-RPC error `-32007` with `data: {cooperative_only: true, outcome: "agent-absent", reason: "agent-absent", trust: "guest-cooperative"}` (`"no guest agent poll observed in current boot generation"`).
3. **Host Input Window Open + `capture_region`:**
   - `converged_click(320, 380)` + `type_text("untitled")` + `input_key` `Cmd+O` opened Finder window `"untitled"` (`structBounds: {left: 7, top: 25, right: 424, bottom: 272}`).
   - `capture_region(x=7, y=25, width=417, height=247)` returned `image/png` (`45520` bytes, `crop: [7, 25, 424, 272]`, `generation: 3`, `sequence: 1`) from shared console framebuffer (`1228800` bytes).
4. **In-Guest Opt-In Installation via Host Input (`Setup Agent`):**
   - Installed `SheepStation Agent` (`APPL/NSGA`, `launchDate: 2216`, `psn: [0, 36700161]`) from `SheepStation Guest Tools:SheepStation Agent:Setup Agent` (`disc_version: 14`) into `System Folder:Startup Items`; verified live presence independently in `process_list` (`census-v1`).
5. **Cooperative Guest-Agent Verbs (`trust: "guest-cooperative"`, `cooperative_only: true`) + Independent Host Witnesses:**
   - `agent_list_finder_windows(max_windows=16)` -> `ok=true, outcome="ok", os_err=0`, `count=2` (`"SheepStation Agent"`, `"SheepStation Guest Tools"`).
   - `agent_open(kind="app", name="SimpleText", creator="ttxt")` -> `ok=true, outcome="ok", os_err=0`; `ui_snapshot(mode="foreground")` independently confirmed `uiOwnership.process.name == "SimpleText"` (`status="QUALIFIED"`).
   - `agent_activate(name="Finder", creator="MACS")` -> `ok=true, outcome="ok", os_err=0`; `ui_snapshot(mode="foreground")` independently confirmed `uiOwnership.process.name == "Finder"` (`status="QUALIFIED"`).
   - `agent_activate(SimpleText)` + `agent_quit(name="SimpleText", creator="ttxt")` -> `ok=true, outcome="ok", os_err=0`; `process_list` (`census-v1`) independently confirmed `SimpleText` absent from process list.
   - `agent_open(kind="doc", hfs_path="untitled:Applications (Mac OS 9):Apple Extras:ColorSync Extras:AppleScript Files:Sample Scripts ReadMe", app_creator="ttxt")` -> `ok=true, outcome="ok", os_err=0`; `ui_snapshot(mode="foreground")` confirmed `SimpleText` active, followed by clean `agent_quit("SimpleText")`.
6. **Negative Controls, Guest Error, Unarmed Refusal & Session Continuity:**
   - `agent_quit(name="Finder", creator="MACS")` -> `-32007`, `data.reason="refused"`, `"Refusing to quit Finder ('MACS')"`.
   - `agent_open(kind="doc", hfs_path="/etc/passwd")` -> `-32007`, `data.reason="refused"`, `"hfs_path must be an HFS path containing ':'"`; `AuditSink` scrubbed `args_summary` to `"hfs_path":"<redacted-path>"`.
   - `agent_open(kind="doc", hfs_path="untitled:DoesNotExist999", app_creator="ttxt")` -> `-32007`, `data.reason="guest-error"`, `data.os_err=-43`, `"guest-error(-43)"`.
   - Burst rate-limit control (`seq:71` in `mcp/audit.jsonl`): after 8 rapid C2 bridge calls within `<1.65s` (`NS_GA_RPC_BUCKET_CAP = 8`), `agent_activate(Finder)` was refused (`-32007`, `reason="refused"`) without breaking subsequent `ui_snapshot` or shutdown.
   - Live unarmed client leg (`mcp_unarmed`, separate `mcp-headless` without `--arm-agent` attached to live `vm_dir`): `list_macs` reported `guest_agent_armed: false`; `agent_list_finder_windows` returned `-32007`, `data.reason="refused"`, `"agent-unarmed: ..."`.
   - Clean OS shutdown via `held_menu_select("Special", "Shut Down")` (`selected: true`) triggered guest PowerDown and clean emulator exit (`exit=0`); subsequent `ui_snapshot(mode="plain")` returned `-32004`, `data.reason="stale-session"`.
7. **`AuditSink` JSONL 1:1 Accounting:**
   - Armed `mcp/audit.jsonl`: `79` JSONL records matching every `mcp-stdio-bridge` `tools/call` and refusal 1:1 (`audit_1to1_match=true`), with `tier="guest-cooperative"` on all C2 verbs and host-path scrubbing verified (`<redacted-path>`).
   - Unarmed `mcp_unarmed/audit.jsonl`: `2` JSONL records (`list_macs` `ok`, `agent_list_finder_windows` `refused` with `reason="refused"`).

---

## 3. Defects Uncovered & Fixed During Live Verification

1. **Host monitor bounds vs. guest QuickDraw screen size (`tools.rs`, `rpc_backend.rs`):** `RPC_METHOD_GET_WINDOW_FRAME` populates `display_width`/`display_height` with `SDL_GetDisplayUsableBounds` (`2560x1569`), while the guest QuickDraw screen is `640x480` (`ui_snapshot.screen`). `resolve_guest_to_host`, `capture_region`, `held_menu_select`, and `read_session_snapshot_for_dir` previously treated `display_width`/`display_height` as guest dimensions, scaling pointer clicks to ~1/4 (`(320, 380) -> (80, 116)`). Fixed to read guest dimensions from `ui_snapshot.screen` (falling back to canvas `window_width` x `window_height`) and pin `canvas_size` to `frame.width` x `frame.height`.
2. **USB HID pointer convergence & ADB key-ring pacing (`tools.rs`):** `converged_click` and `held_menu_select` now re-send `input_pointer` inside the convergence loop (USB HID drops the initial `!was_valid` event to establish an origin); `type_text` paces key edges at `15ms` (above the `11ms` ADB autopoll cadence) to avoid overflowing `ADB_HLE_KEY_RING_SIZE`.
3. **Classic Mac OS unmeasured menu visual scan & headless signals (`gestures.rs`, `tools.rs`, `mcp-headless.rs`):** Added border scanning in `locate_menu_item_bounds_visual` when `menuWidth`/`menuHeight` report sentinel `-1` prior to `CalcMenuSize`, added post-`Button(0, true)` menu draw settle and pre-release cursor convergence in `held_menu_select`, and fixed `mcp-headless` `rpc_socket` discovery + `SIGUSR1`/`SIGHUP` process signaling for `shutdown_vm`/`restart_vm`.
