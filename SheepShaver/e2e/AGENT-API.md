# Driving the classic-Mac guest from code — the `sse2e` agent API

> **Status:** Reference (`origin/main` shipped surface). For the `#3537` 4-layer `sse2e/` module
> architecture (Waves 1–3 shipped on `origin/main`), failure-bundle schema, and Layer 1–4
> contracts (`session`, `guards`, `failure_bundle`, `waits`, `driver`, `menus`, `finder`,
> `file_dialog`, `ocr`, `journey`), see [`ARCHITECTURE.md`](ARCHITECTURE.md). Repo Python observes
> and drives SheepShaver through `sse2e` (`UiDriver` / `GuestSession` / `uidump` / `vnc`); no MCP
> server is needed.

## The two sensors + the actuator

| | Module | Use it for |
|---|---|---|
| **Structured introspection** | `sse2e.uidump` | windows / dialogs / controls / menus as objects with **global (VNC-clickable) coords** — find & click by *name*. Best for dialog/standard apps. |
| **Screenshot + perceptual hash** | `sse2e.vnc.capture` + `sse2e.imagecmp` | "what's on screen / has it changed / who owns the menu bar" — the fallback when introspection can't see an app (Carbon/fullscreen — see Gotchas). |
| **Input** | `sse2e.vnc` | `click(x,y)`, `menu_select(...)`, `key(name)`, `type_text(s)`, `capture(path)`. |

## Read API (`sse2e.uidump`)

```python
from sse2e import uidump

snap = uidump.snapshot(dump_dir, timeout=5.0)   # one Backend-A snapshot (see "how it connects" below)
snap.front_window()            # -> Window | None
snap.front_dialog()            # -> the frontmost dialogKind Window | None
snap.find(title_contains="Speedometer")          # -> [Window]
snap.menu_bar                  # -> MenuBar (.menus, .menu("File"))
snap.screen_depth()            # -> int (1/2/4/8/16/32)
print(snap.render())           # ASCII dump of the whole UI (great for an agent to "look")

# Objects: Window(.title, .window_class, .is_dialog, .visible, .active, .items, .content_bounds ...),
#          Item(.type, .text, .rect (.center), .enabled, .value, .hilite, .popup, .checked, .dimmed, .default),
#          PopupInventory(.available, .reason, .menu_id, .selected_index, .selected_label, .items),
#          MenuBar/Menu/MenuItem(.text, .cmd_key, .enabled); Menu also has .left/.width/.height.

# Convenience finders / waiters:
win  = uidump.wait_for_window(dump_dir, title_contains="Save", timeout=10)   # poll until it appears
win  = uidump.assert_window(snap, title_contains="Speedometer")              # raise if absent
item = uidump.find_item(win, text="OK")                                      # a control by name
mi   = uidump.find_menu_item(snap, "Open", menu="File")                      # a menu item (+ .cmd_key)
```

For a standard Classic popup CDEF, `item.popup.available` means Backend A authenticated the menu ID,
1-based selection, and selected-label/control-title equality. `.items` contains ordered
`.label`/`.enabled` choices. An untrusted walk has `available == False` and a reason, never a partial
inventory. These fields describe choices, not clickable row geometry.

### Live item state ([#1046](https://github.com/khawkins98/NewSheep/issues/1046)) — `.rect`/`.text` are now "best available", not just the DITL template

`Item.rect`/`.text` prefer a live ControlRecord, ParamText, or focused TERecord over the authored
resource template; `Item.authored` retains that template. Items also expose `.hidden` (classic
`+16384` `HideDialogItem`), `.on_screen`, `.actionable` (control, live, visible, unhidden, undimmed,
and enabled; always `False` for non-controls), `.live_state`, and non-live `.live_reason`.
All are `None` on pre-[#1046](https://github.com/khawkins98/NewSheep/issues/1046) snapshots: absence is never "actionable."

```python
default = uidump.default_button(win)          # the default button, but ONLY if actionable; else None
if default is not None:
    uidump.click_item(v, snap, win, default=True)   # click_item ALSO refuses hidden/non-actionable
```

`click_item()` now refuses (naming the reason) a hidden item or one with `actionable is False`, in
addition to its existing disabled/occluded-modal checks. `find_item(..., actionable=True)` filters
to items [#1046](https://github.com/khawkins98/NewSheep/issues/1046) has proven safe to click. See [SheepShaver/docs/UI-INTROSPECTION.md](../docs/UI-INTROSPECTION.md#live-item-state-plan-2e-1046)
for the full field contract and why this exists ([#1027](https://github.com/khawkins98/NewSheep/issues/1027)'s stuck-alert bug: a reported default-button rect
was the authored template, not where the live control actually was).

## Act API (`sse2e.vnc` + the click helpers)

```python
from sse2e import newworld, uidump
from sse2e.vnc import Vnc

# Read the slot/run VNC port from prefs (never hardcode 5950), or use GuestSession / UiDriver:
port = int(newworld.pref_value(run_dir / "prefs", "vncport"))
v = Vnc(port=port)
v.click(*item.rect.center)     # click a control found above
v.type_text("AltiVec"); v.key("super-o")   # Finder type-select launch (type name -> Cmd-O)
v.key("enter"); v.capture("/tmp/shot.png")

# Or let uidump find + click in one call:
uidump.click_item(v, snap, win, text="Continue")   # find the named control, click its center
uidump.click_window(v, snap, win)                  # click a window's clickable point
```

Classic pull-down menus need a held-button gesture. `menu_select(menu_x, item_x, item_y)` keeps the
button down from title to item; two `click()` calls can dismiss the menu or select an intermediate
position on NewWorld's relative ADB bridge. The wrapper limits vncdotool's drag to 20 steps so it
finishes within the transport timeout.

Do not hardcode `640x480` menu or item coordinates. Read live menu metadata from `uidump`, sync
guest-to-canvas scaling with `uidump.sync_guest_geometry(vnc, snap)`, use `cmd_key` when available,
and otherwise use `Menu.left` / [`MENUBAR-READ-SPEC.md`](MENUBAR-READ-SPEC.md) bounds with
`Vnc.held_menu_review_select()` to inspect and select from the open menu frame:

```python
snap = uidump.snapshot(dump_dir)
restart = uidump.find_menu_item(snap, "Restart", menu="Special")
assert restart.enabled
special = snap.menu_bar.menu("Special")
assert special is not None and special.left is not None

uidump.sync_guest_geometry(v, snap)
if restart.cmd_key:
    v.key(f"super-{restart.cmd_key.lower()}")
else:
    # Review the open menu PNG while button 1 stays held (never blind Y-index math):
    menu_x = special.left + 12  # or midpoint with next menu.left / MenuBarHeader.lastRight
    v.held_menu_review_select(menu_x, 10, "/tmp/special-menu.png", review_bounds_fn)
```

The `#3537` `MenuBar` fields (`lastRight` / `menuTitleRight`, `submenus`, 4-byte item trailer) and
the shipped `sse2e.menus` / `UiDriver` (`sse2e.driver`) APIs (`#3549`, `#3554`) automate this
directly; see [`ARCHITECTURE.md`](ARCHITECTURE.md).

### Dynamic ports, same-PID Restart, C2.0 RPC, and slot-lease binding

- **Dynamic VNC ports:** Slot-protocol (`ss-slot-boot.sh`) and SheepStation launches allocate a
  port into the run's generated `prefs` (`5900 + slot`). Direct runners allocate an exclusive
  `flock`-backed port in `5960..5999` via `sse2e.ports`. Read `prefs` instead of assuming `5950`:

```python
from sse2e import newworld
from sse2e.vnc import Vnc

port = int(newworld.pref_value(run_dir / "prefs", "vncport"))
v = Vnc(port=port)
```

- **Same-PID in-process Restart (`#3360`/`#3411`):** On the supported Mac OS 9.2.2 (`v02.28`) path
  and in SheepStation, authentic Cuda Restart resets **in-process on the same emulator PID** (the
  older exit-75 relaunch architecture is retired). Authentic guest `RESET`, Cuda unwind,
  post-reset `[READY]`, and final `POWERDOWN` stay on the same live PID, slot `boot.log`, and VNC
  port. `make e2e-newworld-restart` (`run_newworld_restart.py` + `restart_contract.py`) tests
  repeated same-PID Restart (`--cycles=2`), and `run_native_atapi_install.py --packaged` /
  `make e2e-golden-path` exercise it on the packaged product path. When deliberately closing and
  reconnecting `Vnc` across a transition, preserve vncdotool's global Twisted reactor until final
  teardown:

```python
from sse2e import vnc as vnc_driver

v.close(shutdown_reactor=False)
# ...reconnect on the same port once the next phase is ready...
v = Vnc(port=port)
v.close(shutdown_reactor=False)
vnc_driver.shutdown()
```

- **C2.0 RPC:** Attach `sse2e.rpc.RpcClient.connect(rpc_sock)` to the Unix socket published in
  `[RPC] C2.0 server listening at <path>`.
- **Exact slot-lease binding:** Never derive run identity by scraping logs. Bind every query and
  input step to the slot `lease` file (`emu_pid`, `start`, `rundir` — matching
  `exact_lease_identity()` in `SheepShaver/tools/guest-file-mapping-probe/run_acceptance.py`,
  `LifecycleLeaseGuard` in `run_newworld.py`, and `uidump.lease_bound_snapshots()`) and refuse
  immediately if the lease disappears, rolls over, or exits.

## A worked example (launch an app, drive a dialog, read a menu)

Prefer `GuestSession`, `UiDriver`, and `JourneyRunner` (or `sse2e.app_runner.run_app_workload` — see
`run_audion_workload.py` as the reference `AppWorkloadSpec` runner) so boot admission, dynamic VNC
port resolution, slot-lease verification, `GuardPipeline`, and conditional shutdown are automatic:

```python
from sse2e import app_ui, guards, journey, menus, session as session_mod
from sse2e.driver import UiDriver

with session_mod.GuestSession(source_disk, dump_dir, profile="newworld-e2e-v0228") as sess:
    vnc = sess.attach_vnc()
    with UiDriver(sess, vnc=vnc, dump_dir=dump_dir, artifacts_dir=artifacts) as drv:
        def step_drive(ctx: journey.JourneyContext) -> None:
            ctx.finder.open_app("Audion 3", parent_title="Audion 3.0.2")
            app_ui.dismiss_startup_dialogs(ctx, modal_rules=(), ready_predicate=...)
            snap = menus.wait_for_menu_ready(drv, menu_title="File", item_text="Open…")
            menus.select_menu(drv, "File", "Open…", snapshot=snap)

        spec = journey.JourneySpec("demo", (journey.JourneyStep("drive", step_drive),))
        res = journey.JourneyRunner().run(spec, journey.JourneyContext(sess, drv, artifacts))
        if res.ok:
            sess.shutdown()
```

For the supported Mac OS 9.2.2 (`v02.28`) product path, use `make e2e` (`run_newworld.py` on
`newworld-e2e-v0228`), `run_newworld_workload.py` (`make e2e-newworld-workload`),
`run_audion_workload.py` (reference `sse2e/app_runner.py` workload), `run_apps_922.py`,
`run_appleworks_smoke.py`, `run_net_fetch_922.py`, `run_photoshop_smoke.py`, and the shared
primitives in `sse2e/` (`ARCHITECTURE.md`). `run_workload.py` (`make e2e-workload`) and
`scenario.run_workload` cover only the softly deprecated OldWorld (ROM 1.1 / Mac OS 8.6) path.

## How it connects (and the load-bearing gotcha)

- **Two snapshot transports (`NS_UI_DUMP_DIR` launch-time vs. live-attachable `RPC_METHOD_UI_SNAPSHOT`):**
  Set `NS_UI_DUMP_DIR` before spawning SheepShaver for the launch-time file-polled snapshot path
  (`ns_ui.req` / `ns_ui.done`) used by `uidump.snapshot()` and `NS_UI_FOREGROUND_SNAPSHOT=1`
  (`foreground_snapshots()` / `dialog_text_snapshots()`). For any already-running emulator (with or
  without `NS_UI_DUMP_DIR`), attach live over C2.0 RPC via `RPC_METHOD_UI_SNAPSHOT` (`id=17`,
  `RpcClient.ui_snapshot(nonce=...)`, `#3549`), `UiDriver` (`sse2e.driver`, `#3554`), or the
  read-only `inspect_ui.py` CLI (`#3551`); see [`ARCHITECTURE.md`](ARCHITECTURE.md).
- **Never kill emulators by process name.** Use the slot launcher (`ss-slot-boot.sh`) for isolated
  prefs, ports, and exact-PID ownership (`exact_lease_identity()` / `LifecycleLeaseGuard`); use the
  boot lock (`ns-boot-lock.sh`) and machine-wide lease for timing runs. Agents must not boot or
  terminate the user's instance (see [`README.md`](README.md) and [`../tools/README-slots.md`](../tools/README-slots.md)).
- **Carbon/fullscreen apps are invisible to introspection.** They return degenerate windows and their error
  alerts emit no signal; use screenshot + menu-bar pHash (`imagecmp.region_phash` /
  `workload.classify_launch`) and `sse2e.ocr` (confirm-never-refute: `OcrUnmeasured` -> `INCONCLUSIVE`).
- **Coordinates are global** — call `uidump.sync_guest_geometry(v, snap)` first so guest
  coordinates (`item.rect.center`, menu coords) map 1:1 to the VNC canvas.
- **Input is synthetic but guest-authentic.** VNC events enter emulated ADB; they do not directly mutate
  guest controls, cursor state, Cuda packets, or lifecycle markers.
- **SIGHUP does not prove a menu claim.** It exposes the guest power dialog through the host Power-key hook.
  Use `held_menu_review_select()` / `menu_select()` when the acceptance claim names a Finder menu item.
- **Wait discipline:** prefer bounded predicates over blind sleeps; see [`READINESS-WAITS.md`](READINESS-WAITS.md)
  (and keep explicit `RESTORE` waits for Finder spatial window restoration).

## CLI

`make ui-dump` (or `python -m sse2e.uidump <dump_dir>`) prints a live snapshot once an emulator is
running with `NS_UI_DUMP_DIR` set.
