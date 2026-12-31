# Driving the classic-Mac guest from code: the guest-driving API

> **Status:** Reference (transport-neutral native console default, `#154` / `#163`). For the `#3537`
> 4-layer `sse2e/` module architecture, failure-bundle schema, and Layer 1-4 contracts
> (`session`, `guards`, `failure_bundle`, `waits`, `driver`, `menus`, `finder`, `file_dialog`,
> `ocr`, `journey`), see [`ARCHITECTURE.md`](ARCHITECTURE.md). For the full RPC read-method table,
> trust tiers, refusal meanings, and timeouts, see
> [RPC Guest-State Read API Reference](../docs/UI-INTROSPECTION.md#rpc-guest-state-read-api-reference).

## Layering: E2E harness vs. in-app MCP server

SheepStation uses one owner-bound C2.0 engine RPC (`SheepShaver/src/Unix/rpc.h`) across both
guest-driving stacks:

1. **Deterministic E2E / CI harness (`sse2e`):** Python runners drive and verify Mac OS 9.2.2
   through `GuestSession.attach_console()` -> `RpcConsole` (owner-bound C2.0 Unix-socket RPC for
   input and `CONSOLE_FRAME` shared-memory frames for capture, the default `shm` transport since
   Wave 4 `#156`; `--without-vnc` release builds ship zero VNC dependencies).
2. **In-app MCP server (`SheepStation/core/src/mcp/`):** Opt-in, off by default per Mac in
   SheepStation Settings, built around a Tauri-free Rust core (`mcp-stdio-bridge` over a `0600`
   Unix socket, per-client pairing tokens, per-capability consent, persistent audit log, and
   immediate revocation). A separate `mcp-headless` binary links the same core for dev/CI use.
3. **Cooperative Guest Agent (`SheepStation Agent`, C2 `#159`):** Optional background-only Mac OS 9
   app (unchecked by default in Guest Tools v14, inert without the `'SHST'`/`'Baah'` host guard)
   polled over `OP_DEBUG_STR` (`0xfe67`) when armed per session (`NS_GUEST_AGENT_ARM=1` + nonce)
   and reached through `RPC_METHOD_GUEST_AGENT_REQUEST` (`75`).

## Capability tiers

Keep capability tiers distinct across code, docs, and tool descriptions:

| Tier | Examples | Trust & gate eligibility |
|---|---|---|
| **Host-observed, read-only** | Plain `UI_SNAPSHOT` (`17`), `VOLUME_LIST` (`37`), `INPUT_CURSOR_POINT` (`41`), `CONSOLE_FRAME` (`46`) SHM, `SUBSCRIBE_EVENTS` (`48`), `GET_WINDOW_FRAME` (`51`), `GET_VM_SLEEP` (`61`), `GET_SNAPSHOT_STATUS` (`66`), `GET_SEAMLESS` (`68`), `GET_MEDIA_CAPTURE` (`70`), `EXTFS_LIST_ROOTS` (`71`), `GET_STATS` (`14`) | **Witness-grade.** Reads host state or bounded guest memory without running guest Toolbox traps. |
| **Host-initiated guest queries** | `UI_SNAPSHOT` with `ownership:"foreground-v1"` or `processes:"census-v1"` (and optional `dialogText:"static-v1"`) | **Witness-grade only** with nonce binding, guest-owned buffer guards/disposal receipts, clear `DSErrCode [$AF0]`, and named-arm qualification (`9.2.2 x v02.28`). |
| **Guest-cooperative** | `RPC_METHOD_GUEST_AGENT_REQUEST` (`75`: `open`, `quit`, `activate`, `list_finder_windows`, `read`, `run_script`, opt-in `get_finder_selection`) | **Setup and convenience only; never a gate verdict.** Confirm effects with host-observed witnesses. |
| **Dev-only (compiled out of releases)** | `READ_MEMORY` (`15`), `DUMP_REGISTERS` (`16`), `MEM_SEARCH` (`23`), `MEM_READ_JSON` (`24`), `RUNTIME_PC_PROBE` (`43`), `CPU_STATE_SNAPSHOT` (`44`), `SET_PREF` (`10`) | Excluded from release MCP builds (`mcp-dev-tools` cargo feature off) and release engine builds (`NS_ENABLE_DIAGNOSTICS=0`). |

## Sensors and actuators (`sse2e`)

| Role | Module | Use it for |
|---|---|---|
| **Structured introspection** | `sse2e.uidump` / `RpcClient.ui_snapshot()` | Windows, dialogs, controls, and menus with global console-clickable coordinates: find and click by name. Best for dialogs and standard Classic apps. |
| **Framebuffer capture + pHash** | `RpcConsole.capture()` / `capture_region()` + `sse2e.imagecmp` | "What is on screen / did it change / who owns the menu bar" fallback when introspection cannot see Carbon/fullscreen apps (see gotchas). |
| **Input** | `RpcConsole` (`sse2e.console_frame`) + `UiDriver` (`sse2e.driver`) | `click(x, y)`, `click_when_converged(...)`, `menu_select(...)`, `held_menu_review_select(...)`, `input_gesture(...)`, `input_gesture_capabilities()`, `cancel_input_gesture()`, `key(name)`, `type_text(s)`, `capture(path)`, `capture_region(rect, path)`. |

## Read API (`sse2e.uidump` and `RpcClient`)

```python
from sse2e import uidump

snap = uidump.snapshot(dump_dir, timeout=5.0)   # or UiDriver / RpcClient.ui_snapshot(nonce=...)
snap.front_window()            # -> Window | None
snap.front_dialog()            # -> the frontmost dialogKind Window | None
snap.find(title_contains="Speedometer")          # -> [Window]
snap.menu_bar                  # -> MenuBar (.menus, .menu("File"))
snap.screen_depth()            # -> int (1/2/4/8/16/32)
print(snap.render())           # ASCII dump of the whole UI

# Convenience finders / waiters:
win  = uidump.wait_for_window(dump_dir, title_contains="Save", timeout=10)
win  = uidump.assert_window(snap, title_contains="Speedometer")
item = uidump.find_item(win, text="OK")
mi   = uidump.find_menu_item(snap, "Open", menu="File")
```

For a standard Classic popup CDEF, `item.popup.available` means Backend A authenticated the
menu ID, 1-based selection, and selected-label/control-title equality. `.items` contains ordered
`.label`/`.enabled` choices; untrusted walks return `available == False` with a reason, never a
partial inventory.

Typed read wrappers in `sse2e.rpc.RpcClient` (`ui_snapshot`, `volume_list`, `input_cursor_point`,
`get_window_frame`, `get_vm_sleep`, `get_snapshot_status`, `get_seamless`, `get_media_capture`,
`extfs_list_roots`, `get_stats`) and `SheepStation/core/src/rpc_client.rs` share generated
method IDs and capability-tier tables from `tools/rpc_schema.json`. Timeouts and explicit
unavailability (`snapshotStatus:"UNAVAILABLE"`) raise `RpcTimeoutError` / `RpcUnavailableError`
rather than returning empty results. See the
[RPC Guest-State Read API Reference](../docs/UI-INTROSPECTION.md#rpc-guest-state-read-api-reference).

### Live item state (`#1046`)

`Item.rect`/`.text` prefer a live `ControlRecord`, `ParamText`, or focused `TERecord` over the
authored DITL template (`Item.authored`). Items also expose `.hidden` (`+16384` `HideDialogItem`),
`.on_screen`, `.actionable` (control, live, visible, unhidden, undimmed, and enabled; always
`False` for non-controls), `.live_state`, and `.live_reason`.

```python
default = uidump.default_button(win)          # only if actionable; else None
if default is not None:
    uidump.click_item(console, snap, win, default=True)   # refuses hidden/non-actionable items
```

See [UI-INTROSPECTION.md](../docs/UI-INTROSPECTION.md#live-item-state-plan-2e-1046) for the full
field contract.

## Act API (`RpcConsole` + `uidump` helpers)

`GuestSession.attach_console()` (and `session.open_console_for_log()`) defaults to `shm`
(`RpcConsole` over owner-bound C2.0 RPC + `CONSOLE_FRAME` SHM). Pass `NS_CONSOLE_OWNER_PID` and
`NS_CONSOLE_MANAGED=1` when launching `SheepShaver` directly (`session.apply_console_transport_env`
handles this automatically):

```python
from sse2e import rpc, session, uidump

console = session.open_console_for_log(boot_log, timeout=15.0)
console.click(*item.rect.center)
console.type_text("AltiVec")
console.key("super-o")
console.capture("/tmp/shot.png")

# Or let uidump find + click by name:
uidump.click_item(console, snap, win, text="Continue")
uidump.click_window(console, snap, win)
```

Classic pull-down menus require a held-button gesture (`menu_select(menu_x, item_x, item_y)`).
Do not hardcode `640x480` coordinates: read live menu metadata from `uidump`, sync guest-to-canvas
scaling with `uidump.sync_guest_geometry(console, snap)`, prefer `cmd_key` when present, and
otherwise use `Menu.left` / [`MENUBAR-READ-SPEC.md`](MENUBAR-READ-SPEC.md) bounds with
`RpcConsole.held_menu_review_select()` or `sse2e.menus.select_menu()`:

```python
snap = uidump.snapshot(dump_dir)
restart = uidump.find_menu_item(snap, "Restart", menu="Special")
assert restart.enabled
special = snap.menu_bar.menu("Special")
assert special is not None and special.left is not None

uidump.sync_guest_geometry(console, snap)
if restart.cmd_key:
    console.key(f"super-{restart.cmd_key.lower()}")
else:
    menu_x = special.left + 12
    console.held_menu_review_select(menu_x, 10, "/tmp/special-menu.png", review_bounds_fn)
```

### Bounded guest-timed native gestures (`#228`)

For repeatable held drags, multi-point drawing strokes, scrollbar drags, and held menus without
host-sleep drift or guest software, use `RpcConsole.input_gesture()` (backed by
`RPC_METHOD_INPUT_GESTURE = 76`, `host_control`; inspired by Pit Forster's
[AppleBridge virtual mouse experiment](https://td5.390er.de/applebridge/virtual-mouse-power-mac-g4-illustrator-8/)):

```python
caps = console.input_gesture_capabilities()
assert caps["capabilities"]["supported"]

steps = console.build_polyline_gesture_steps(
    ((150, 210), (225, 275), (300, 200), (375, 275), (450, 210)),
    button=0,
    start_dwell_ticks=3,
    waypoint_dwell_ticks=1,
    end_dwell_ticks=3,
)
reply = console.input_gesture(steps, path="linear", tolerance_px=0, settle_ticks=1)
assert reply["ok"] and reply["release_confirmed"]
```

- **Zero guest software:** runs through normal emulated USB/ADB input with MCP off and without
  AppleBridge or SheepStation Agent. Standard profiles and `usb_hid_mouse.h` are unchanged;
  `Mouse [$0830] == RawMouse [$082C] == MTemp [$0828]` plus `settle_ticks` VBL dwell stay inside
  the `#228` gesture scheduler.
- **Fail-closed safety:** invalid or oversized plans are rejected before pressing (`status="rejected"`).
  Cancellation (`console.cancel_input_gesture()`), peer disconnect, physical user takeover, or
  warm Restart abort immediately; stalled guest polling reports `unconfirmed_release=True`
  explicitly, and zero queued input crosses a Restart boundary.
- **Authorized MCP parity:** external MCP clients access the same bounded RPC through the
  `input_gesture` tool gated by `control_input` consent (`SheepStation/core/src/mcp/tools.rs`).
  Without `control_input` consent, `input_gesture` is denied before any RPC call; physical user
  input pauses MCP control immediately. MCP replies are never gate verdicts;
  `run_mcp_live_922.py` tests MCP itself and judges it from other evidence.
- **Test guidance:** the clean-room Retro68 fixture lives in
  [`SheepShaver/tools/guest-gesture-probe/`](../tools/guest-gesture-probe/README.md) and the live
  Mac OS 9.2.2 (`v02.28`) harness is `SheepShaver/e2e/run_native_gestures_922.py`. Always score
  runs with Guest Tools Direct Pointer active (`direct_pointer_ext=1`) separately from clean
  unassisted runs (`direct_pointer_ext=0`).

### Same-PID Restart, C2.0 RPC, and exact slot-lease binding

- **Same-PID in-process Restart (`#3360`/`#3411`):** On Mac OS 9.2.2 (`v02.28`), authentic Cuda
  Restart resets in-process on the same `emu_pid`, `boot.log`, and C2.0 RPC endpoint. Use
  `GuestSession.await_same_pid_restart()` and `GuestSession.reconnect_console()` across Restart;
  `RpcConsole` rejects stale sessions after Restart, display resize, or engine exit.
- **C2.0 RPC:** Connect `sse2e.rpc.RpcClient.connect(rpc_sock)` to the Unix socket printed on
  `[RPC] C2.0 server listening at <path>`.
- **Exact slot-lease binding:** Never derive run identity by scraping logs. Bind every query and
  input step to the slot `lease` (`emu_pid`, `start`, `rundir` via `exact_lease_identity()` and
  `LifecycleLeaseGuard`), and fail closed if the lease disappears, rolls over, or exits.

## Cooperative Guest Agent (`#159`) and In-App MCP (`#161`)

- **Guest Agent (`RPC_METHOD_GUEST_AGENT_REQUEST = 75`):** When armed (`NS_GUEST_AGENT_ARM=1` +
  `NS_GUEST_AGENT_NONCE`) and installed via Guest Tools (`SheepStation Agent`), `RpcClient` exposes
  `guest_agent_open_app()`, `guest_agent_open_doc()`, `guest_agent_quit()`,
  `guest_agent_activate()`, and `guest_agent_list_finder_windows()`. Every reply is a
  `GuestAgentReply` tagged `trust="guest-cooperative"` and `cooperative_only=True`.
  The experimental agent also supports `guest_agent_get_finder_selection()`,
  which returns a typed `FinderSelection` diagnostic with the same trust boundary.
- **Gate-verdict boundary:** `GuestAgentReply.as_host_verdict()` and
  `rpc.require_host_observed_verdict()` always refuse cooperative replies. Confirm every agent
  action using host-observed witnesses (`UI_SNAPSHOT`, `processes:"census-v1"`, `CONSOLE_FRAME`,
  `DSErrCode [$AF0]`). `SheepShaver/tools/tests/test_gate_verdict_boundaries.py` enforces in CI
  that no gate runner or verdict helper imports MCP or consumes agent replies. The one exception
  is `run_mcp_live_922.py` (`make e2e-mcp-live`), which tests MCP itself and never judges by an
  MCP reply.
- **In-app MCP server:** External MCP clients (Claude Desktop, Cursor, Codex) connect through
  `SheepStation.app/Contents/MacOS/mcp-stdio-bridge` using a per-client pairing token and per-Mac /
  per-capability consent (`observe_ui`, `share_screen`, `control_input`, `agent_verbs`,
  `lifecycle`, and the session-only `read_files` and `run_scripts`). Physical user mouse/keyboard input immediately pauses active MCP control.
  After a Mac restarts, existing MCP connections intentionally receive `-32004 stale-session`
  until the client reconnects (restarting `mcp-stdio-bridge`).

## A worked example (launch an app, drive a dialog, read a menu)

Prefer `GuestSession`, `UiDriver`, and `JourneyRunner` (or `sse2e.app_runner.run_app_workload`,
e.g. `run_audion_workload.py`) so boot admission, SHM console attachment, slot-lease checks,
`GuardPipeline`, and conditional shutdown are handled automatically:

```python
from sse2e import app_ui, journey, menus, session as session_mod
from sse2e.driver import UiDriver

with session_mod.GuestSession(source_disk, dump_dir, profile="newworld-e2e-v0228") as sess:
    console = sess.attach_console()
    with UiDriver(sess, console=console, dump_dir=dump_dir, artifacts_dir=artifacts) as drv:
        def step_drive(ctx: journey.JourneyContext) -> None:
            ctx.finder.open_app("Audion 3", parent_title="Audion 3.0.2")
            app_ui.dismiss_startup_dialogs(ctx, modal_rules=(), ready_predicate=...)
            snap = menus.wait_for_menu_ready(drv, menu_title="File", item_text="Open...")
            menus.select_menu(drv, "File", "Open...", snapshot=snap)

        spec = journey.JourneySpec("demo", (journey.JourneyStep("drive", step_drive),))
        res = journey.JourneyRunner().run(spec, journey.JourneyContext(sess, drv, artifacts))
        if res.ok:
            sess.shutdown()
```

For the supported Mac OS 9.2.2 (`v02.28`) product path, use `make e2e` (`run_newworld.py` on
`newworld-e2e-v0228`), `run_newworld_workload.py`, `run_audion_workload.py`, `run_apps_922.py`,
`run_appleworks_smoke.py`, `run_net_fetch_922.py`, and `run_photoshop_smoke.py`. `run_workload.py`
(`make e2e-workload`) covers only the softly deprecated OldWorld (ROM 1.1 / Mac OS 8.6) path.

## How it connects and gotchas

- **Two snapshot transports (`NS_UI_DUMP_DIR` vs. live `RPC_METHOD_UI_SNAPSHOT`):** Set
  `NS_UI_DUMP_DIR` before launch for file-polled snapshots (`ns_ui.req` / `ns_ui.done`), or attach
  to any running emulator over C2.0 RPC (`RPC_METHOD_UI_SNAPSHOT`, `id=17`, `RpcClient.ui_snapshot()`
  or `inspect_ui.py --slot /tmp/ss-slots/slot0`). Optioned RPC calls (`ownership:"foreground-v1"`,
  `processes:"census-v1"`) service on `OP_IDLE_TIME` post-`[READY]` with a `3500 ms` mailbox
  timeout; raise `RpcClient` socket timeouts above `3.5 s`.
- **Never kill emulators by process name.** Use slot leases (`ss-slot-boot.sh`,
  `exact_lease_identity()`, `LifecycleLeaseGuard`) and `ns-host-lease` / `ns-boot-lock.sh`.
- **Carbon/fullscreen apps are invisible to introspection.** Use `RpcConsole.capture()` /
  `capture_region()`, `imagecmp.region_phash`, and `sse2e.ocr` (confirm-never-refute:
  `OcrUnmeasured` -> `INCONCLUSIVE`).
- **Coordinates are global:** call `uidump.sync_guest_geometry(console, snap)` so guest
  coordinates (`item.rect.center`, menu bounds) map 1:1 to console frames.
- **Input is synthetic but guest-authentic:** RPC pointer/button/key events enter emulated USB HID /
  ADB; they do not mutate guest controls or lifecycle markers directly.
- **SIGHUP does not prove a menu claim:** it triggers the host Power-key hook. Use
  `held_menu_review_select()` / `menu_select()` when verifying a Finder menu item.
- **Wait discipline:** prefer bounded predicates over blind sleeps; see
  [`READINESS-WAITS.md`](READINESS-WAITS.md).

## Non-goals and bounds (`#154`)

- **Neither the MCP server nor the Guest Agent is a gate path.** Gate verdicts stay with
  deterministic runners and in-band, host-observed witnesses. Nothing driven through MCP may be
  quoted as a measured result.
- **Guest self-report is cooperative.** The sole exception is the default-off, nonce-bound
  `[SHEEPSTATION-TESTBENCH]` exit code (`200+N`) under `NS_TESTBENCH=1`.
- **The Guest Agent runs only after Finder is up, with the component installed and armed.**
  Host-side introspection and `DSErrCode [$AF0]` remain the tools for boot walls, crashes, and
  undrawn system errors.
- **Local transport only:** no non-local MCP listener, ever; no HTTP or ExtFS transport for the
  Guest Agent.
- **Strict allowlist:** no raw Apple Event passthrough; `read` only reads local HFS and HFS Plus
  disks without changing files; and `run_script` requires session-only `run_scripts` consent,
  runs under a bounded timeout (`100`..`30_000` ms) and size limit, and is refused while a
  writable Shared Folder is mounted.
- **Sealed EmulOp bridge:** no new EmulOp selector outside `FE40..FE79` (Guest Agent shares
  `OP_DEBUG_STR` `0xfe67` behind `'SHST'`/`'Baah'`).
- **No listener in `SheepStation Machine.app`:** the helper holds JIT and TCC permissions; the
  MCP socket lives only in the `SheepStation` supervisor (or dev-only `mcp-headless`).
- **Supported arm only:** Mac OS 9.2.2 with the `v02.28` ROM.
- **Public safety:** never commit ROM bytes, disassemblies, or guest disk contents.

## Inspect a live or recorded session

After READY, from `SheepShaver/e2e`, pass the slot **directory**, RPC socket,
dump directory or recorded UI JSON. No Guest Tools or VNC server is required.

```sh
.venv/bin/python inspect_ui.py --slot /tmp/ss-slots/slot0 --json
.venv/bin/python inspect_ui.py --snapshot-json ns_ui.A.json --screenshot frame.png --out overlay.png
```

For a native overlay, run in the console owner's Python process with its
existing lease-bound RPC client. The CLI equivalent is `--rpc PATH --out overlay.png`,
but a separate process normally lacks console ownership. A refused capture fails
without taking control or switching to VNC. Legacy VNC requires an explicit
`--vnc-port`. An offline or VNC image has no verified session binding.

```python
from pathlib import Path
from sse2e.inspect_ui import inspect_rpc, render_record

report = inspect_rpc(client, out=Path("overlay.png"))
print(render_record(report))
for menu in report["snapshot"].get("menuBar", {}).get("menus", []):
    for command in menu.get("items", []):
        print(menu["title"], command.get("text"), command.get("cmdKey"), command.get("enabled"))
```

The `inspection-v1` JSON record retains the [snapshot](../docs/UI-INTROSPECTION.md)
with controls, menu items, shortcuts, bounds and guest ticks. Missing keys and
null values mean unknown. Disabled commands have explicit false enabled flags.
The host's `read_at_ns` is Unix time at readback, including when reading an
offline file. Observed lists can be incomplete. The front window, active flag,
dialog record, inferred modality and live focused item are separate observations.
A plain snapshot cannot identify the foreground process.

- `foreground=True` (`--foreground`) requests a Process Manager witness with
  `NS_UI_FOREGROUND_SNAPSHOT=1` armed at launch. Only a validated reply sets
  `front_app`. A refused witness grants no ownership.
- `selection=True` (`--selection`) requests a separate optional Guest Agent
  diagnostic **last**. It may cause Finder activity. Compare the volume, parent
  ID and name within one mount. A container can itself appear selected. Errors,
  partial results and unavailable replies give no authority to open anything.
  Never derive a verdict from the cooperative reply.
- Frames and UI walks are sequential. Native capture checks the same peer,
  session, display generation and size around the walk. A stable display
  cannot establish unchanged content or delivery of later input. Keep raw
  records and captures private because they can contain guest text.

## Compare a passive Finder read with independent evidence

Guarded Finder Opens collect passive selection evidence by default on
eligible developer sessions. No Guest Tools installation or Apple event
is needed. This applies to `finder.open_item`, `open_app`, `dispatch_open`
and paths using them, including launches through a session-owned UiDriver.
It does not start a polling loop or change the guest's VM setting.

**Opt out** with `NS_E2E_FINDER_SHADOW=0` in the runner environment or
`GuestSession(..., finder_shadow=False)`. Mixed Mode and isolated VDE Echo
also accept `--no-finder-shadow`. The old `--finder-shadow` remains valid.
Only an unset variable or `1` permits automatic reads. The host opt-out
wins over the positive CLI flag. Disabled sessions skip the capability
check, memory read and extra focus snapshot. Explicit diagnostic fixture
trials below are separate from automatic observation.

The automatic path requires the v02.28 product profile, a qualified 9.2.2
Finder document window, a session-bound file snapshot and the same leased
console. Use a private `dump_dir` for each live guest. The slot identity
check detects replacement but cannot exclude two producers writing to one
directory. Desktop, arbitrary dump folders, detached clients and unqualified
snapshots skip it. The action must have time left for a full follow-up
focus check before automatic sampling starts. Measured sessions and the sensitive comparisons listed
in the [ledger](../../docs/dev/FINDER-AUTOMATION-INVENTORY.md) opt out.
The reader checks the peer PID on a separate local socket and sends a
zero-byte developer RPC method 15 request. Only an exact typed empty
array with the final acknowledgement allows guest addresses to be sent.
A release refusal leaves the input connection intact.

A redacted `FINDER-SHADOW` record goes to stderr. Keep the underlying
boot log private because emulator refusals can include guest addresses. A `candidate` describes
one window. `exact_name` compares the single selected child with the requested
name. Pass `selection_name` separately to type a prefix, as in
`finder.dispatch_open(driver, "OtNetRecoveryProbe", selection_name="OtNet",
parent_title="TestOut")`.
The result cannot establish volume identity, input recipient or successful
launch. A mismatch or unavailable read neither retries input nor satisfies
a gate. A failed identity check, expired deadline or changed focus stops
the action. The inspector's `--selection` remains a separate opt-in
cooperative experiment.

For a reproducible [highlight comparison](../../docs/dev/FINDER-PASSIVE-INSPECTION-SPIKE.md),
run from SheepShaver with hfsutils and the E2E environment installed.

```sh
PYTHONPATH=e2e:tools/tests:tools/core tools/ns-boot-lock.sh shared --purpose finder-check -- \
  e2e/.venv/bin/python tools/diagnostics/finder-observation.py \
  "$(tools/sheep resolve disk-apps-922)" --pairs 1 --passive
```

Add `--list-view --vm-off` for the other arm. Substitute `--visual-only`
for `--passive` to omit the memory read. Inspect the private
`observations.jsonl` in the printed directory. A null `memory_matches`
means no comparison was possible. Exit zero alone says nothing about agreement.
The pixel reference is specific to this fixture, view and screen geometry.

To stress a scrolling folder, add `--children 96` to the passive command.
Sizes 33, 64 and 96 exercise the larger array layouts. Each repetition
opens the last, first and middle numbered folder by name and checks the
active child window independently. The runner closes that child and waits
for the original volume before the next dispatch. `memory_matches` compares
the observed count and single selected name with the fixture. The three-item
highlight trial also compares IDs. A match does not establish an atomic
selection or volume identity.

The reader needs current-boot VM receipts. On the VM-declined arm it
also requires the measured 256 MiB RAM layout. The VDE runner already
checks generation-specific VM Gestalt after Restart. Other runners lacking
a current VM witness report `unsupported-context` with reason `vm-policy`.
Never substitute a prior boot's selection or switch memory ranges on failure.

## Open an item from a known parent

Use an existing owned UiDriver. This example assumes Zprobe is open in
the [diagnostic fixture](../../docs/dev/FINDER-SELECTION-SPIKE.md).

```python
from sse2e import finder

folder = finder.open_item(driver, "Alpha", parent_title="Zprobe", timeout=30)
print(finder.effective_front_window(folder).title)
```

The driver checks the parent, types the physical selection, verifies the
input context again and waits for a new active target. A matching title
already in front may satisfy the default idempotent request. Pass
`reopen=True` to require a transition. A same-name folder in another
directory cannot be distinguished by title alone. For a one-shot tool
without a persistent window, use `finder.dispatch_open` and supply a
`cursor` callback to record the log position just before Open. The returned
position marks where to start looking for an independent completion event.
