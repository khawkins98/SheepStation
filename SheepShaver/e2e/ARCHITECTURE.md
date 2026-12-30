# SheepShaver `sse2e` Architecture Specification (`#3537`)

> **Status:** Current architecture specification for the `#3537` Mac OS 9 GUI-driving test harness
> modernization program (Waves 0–3 shipped on `origin/main` across `#3538`, `#3540`, `#3543`,
> `#3548`, `#3549`, `#3551`, `#3553`, `#3554`, `#3557`, `#3559`, and `#3561`). Read the
> [Shipped Status Matrix](#2-shipped-status-matrix) for per-component provenance.

This document defines the 4-layer dependency model, module contracts, failure-bundle layout,
and legacy compatibility boundaries for `SheepShaver/e2e/sse2e/`. Usage examples for current
shipped primitives live in [`AGENT-API.md`](AGENT-API.md); runner targets live in
[`README.md`](README.md).

---

## 1. Four-Layer Dependency Rule

All modules under `SheepShaver/e2e/sse2e/` are organized into four strictly downward layers:

```text
Top-level runners & CLIs (SheepShaver/e2e/run_*.py, inspect_ui.py)
   │  (zero run_* imports in Wave 3 migrated runners; legacy shims retained for older callers)
   ▼
Layer 4: Typed Journey Composition      sse2e/journey.py, probe_launch.py, app_runner.py (one-way app_runner -> journey)
   │
   ▼
Layer 3: Semantic OS 9 UI Primitives    sse2e/driver.py, menus.py, finder.py,
   │                                    file_dialog.py, app_ui.py, ocr.py, inspect_ui.py
   ▼
Layer 2: Guards, Evidence & Waits       sse2e/guards.py, failure_bundle.py, waits.py
   │
   ▼
Layer 1: Session, Transport & Observers sse2e/session.py, vnc.py, rpc.py, uidump.py,
                                        ports.py, observe.py, native_nvram.py,
                                        vm_policy.py, shutdown_wait.py, audio_receipt.py,
                                        altivec_census.py, hfs_extract.py, hfs_replace.py,
                                        shared_driver.py, ...
```

### Hard Import Invariants

1. **Strictly downward within `sse2e/`:** Layer `N` may import only from Layer `< N` (and Python
   stdlib / declared dependencies). Layer `N` must never import Layer `> N`.
2. **Zero `sse2e -> run_*` up-imports:** No module under `SheepShaver/e2e/sse2e/` may import any
   top-level `run_*.py` script (retired in `#3548` across `sse2e/install_ownership.py`,
   `sse2e/nvram_lane.py`, `sse2e/nvram_app.py`, `sse2e/nvram_reset_lane.py`, and
   `sse2e/native_nvram.py`).
3. **Zero `run_*` import cycles in migrated 9.2.2 runners:** Active 9.2.2 runners (`run_newworld_workload.py`,
   `run_apps_922.py`, `run_appleworks_smoke.py`, `run_net_fetch_922.py`,
   `run_photoshop_smoke.py`, and the `app_runner.py` reference template `run_audion_workload.py`)
   use Layers 1–4 instead of importing private `_`-prefixed helpers across sibling runners or forming
   cycles (`#3557`, `#3559`, `#3561`, `#3579`). Re-exported public names remain available via thin
   backwards-compatible shims where older sibling callers still import them.
4. **Legacy 9.2.1 / OldWorld boundary:** OldWorld `run_workload.py` (ROM 1.1 / Mac OS 8.6) and the
   ~4,210 LOC of 9.2.1 single-step calibration/inspection modes in `run_native_atapi_install.py`
   remain intact behind thin backwards-compatible shims in `run_newworld.py`,
   `run_newworld_benchmark.py`, and `run_photoshop_smoke.py`.

---

## 2. Shipped Status Matrix

All Wave 0–3 architecture modules and active 9.2.2 runner migrations have landed on `origin/main`:

| Component | Shipped on `origin/main` | `#3537` Wave / PR |
|---|---|---|
| Low-level transport & sensors (`vnc.py`, `rpc.py`, `uidump.py`, `ports.py`, `observe.py`, `imagecmp.py`) | **Yes** — baseline `NS_UI_DUMP_DIR` file-poll + `NS_UI_FOREGROUND_SNAPSHOT=1` + `held_menu_review_select` + `ports.py` `5960..5999`, extended with `MenuBar.last_right` / `Menu.title_right` / `submenus` / 4-byte item trailer parsing and `RpcClient.ui_snapshot(nonce=...)` (`METHOD_UI_SNAPSHOT = 17`) | Baseline + **Wave 1–2 (`#3549`, `#3554`)** |
| `sse2e/session.py` (`GuestSession`, slot/lease/media helpers) | **Yes** — consolidated `GuestSession`, `SlotRunner`, `LeaseBoundClient`, `LifecycleLeaseGuard`, `HostExclusiveLease`, `_shared_boot_admission`, `clone_disk`, and SU helpers; removed all `sse2e -> run_*` up-imports | **Wave 1 (PR 1a, `#3548`)** |
| `sse2e/guards.py`, `sse2e/failure_bundle.py`, `sse2e/waits.py` | **Yes** — unified 5-detector `GuardPipeline`, `schema_version = 1` failure bundles, and bounded positive-observable / `restore_settle()` waits | **Wave 1 (PR 1b, `#3543`)** |
| C++ `MenuBar` fields (`lastRight`/`menuTitleRight`, `submenus`, 4-byte item trailer) & CPU-thread `RPC_METHOD_UI_SNAPSHOT` (`id=17`) mailbox | **Yes** — `ui_introspect.cpp` emits full `MenuBar` bounds/submenus/trailers and `main_unix.cpp:3783` / `ns_ui_snapshot_mailbox.h` / `rpc_unix.cpp` service live nonced snapshots on the CPU thread (0-arg compatible) | **Wave 1 (PR 1c, `#3549`)** |
| `sse2e/driver.py`, `sse2e/menus.py` | **Yes** — `UiDriver` facade, command-key/held-drag `select_menu` & `select_submenu` using live `MenuBar` bounds, and closed-loop `select_popup` CDEF driver | **Wave 2 (PR 2a, `#3554`)** |
| `sse2e/finder.py`, `sse2e/file_dialog.py` | **Yes** — Control-Strip-aware Finder navigation & consecutive-frame `quit_to_finder()` convergence, plus structural StandardFile / Navigation Services Open & Save helpers | **Wave 2 (PR 2b, `#3553`)** |
| `sse2e/ocr.py` confirm-never-refute gate + region OCR helpers & dev inspection CLI (`inspect_ui.py`, `sse2e/inspect_ui.py`) | **Yes** — `ocr.read()`, `tests/test_ocr_policy.py` (`PENDING_MIGRATION` cleared after `#3559`), `RegionOcrResult` / crop/delta OCR helpers, and read-only `inspect_ui.py` CLI | Baseline + **Wave 2 (PR 2c, `#3551`)** |
| `sse2e/journey.py`, `sse2e/app_runner.py`, `sse2e/app_ui.py`, `sse2e/audio_receipt.py`, `sse2e/altivec_census.py`, `sse2e/hfs_extract.py`, & active 9.2.2 runner migrations | **Yes** — typed `JourneySpec`/`JourneyRunner` + `run_newworld_workload.py` (`#3557`), `run_apps_922.py` / `run_appleworks_smoke.py` / `run_net_fetch_922.py` (`#3559`), `run_photoshop_smoke.py` (`#3561`), plus Layer-4 `app_runner.py` (CLI/staging/lifecycle/receipts), Layer-3 `app_ui.py` & `menus.wait_for_menu_ready`, Layer-1 `altivec_census.py` / `hfs_extract.py` / extended `audio_receipt.py`, and the `run_audion_workload.py` reference template (`#3579`) | **Wave 3 (`#3557`, `#3559`, `#3561`) + `#3579`** |

---

## 3. Layer 1 — Session, Transport & Observers

### `sse2e/session.py` (Shipped: Wave 1 PR 1a, `#3548`)

Single owner of guest process lifecycle, admission, slot-lease binding, media cloning, and
per-run configuration:

- **Moved & consolidated classes/helpers:**
  - `SlotRunner` and `LeaseBoundClient` (from `run_newworld_benchmark.py`)
  - `LifecycleLeaseGuard`, `LifecycleLeaseIdentity`, `LifecycleLeaseError` / `NotPublished` /
    `Exited`, `lifecycle_lease_identity`, `wait_for_lifecycle_lease`, `revalidate_lifecycle_lease`,
    `HostExclusiveLease`, `HostExclusiveError`, `OutputReader`, `stop_unbound_relay`,
    `final_artifact_refusal` (from `run_newworld.py`)
  - `_shared_boot_admission` / `BootAdmissionError` (from `run_photoshop_smoke.py`)
  - Wraps `sse2e/native_nvram.py`, `sse2e/vm_policy.py`, `sse2e/shutdown_wait.py`, per-run
    `clonefile` disk cloning (`clone_disk`), and Software Update schedule helpers
    (`apply_su_schedule`, `su_tokens` via `sse2e/guest_software_update.py`).
- **`GuestSession` facade:**
  - Owns boot admission (`shared` vs `exclusive`), exact slot-lease identity (`emu_pid`, `start`,
    `rundir` — never log-scraping for run identity), dynamic VNC port resolution (`prefs`
    `vncport` or `sse2e.ports`), C2.0 RPC client attachment, and progress-aware authentic shutdown.
  - Supports **in-process same-PID Restart** (`#3360`/`#3411`): a Restart keeps the same `emu_pid`,
    `start`, `rundir`, slot `boot.log`, and VNC port while advancing lifecycle epochs.
  - **Pluggable snapshot transport:**
    1. **File-poll transport (`NS_UI_DUMP_DIR`):** launch-time directory handshake (`ns_ui.req` /
       `ns_ui.done` / `ns_ui.A.json`) used today by `uidump.snapshot()` and
       `NS_UI_FOREGROUND_SNAPSHOT=1`.
    2. **RPC mailbox transport (`RPC_METHOD_UI_SNAPSHOT`, `id=17`):** live-attachable on any
       running emulator (shipped in Wave 1 PR 1c, `#3549`). Services requests on the CPU thread via
       an atomic mailbox (`SheepShaver/src/include/ns_ui_snapshot_mailbox.h`, modeled on
       `ns_cpu_state_snapshot.h`: zero idle cost when quiescent, unbounded `std::string` reply
       removing the 16 KiB static cap, caller/sequence nonce echoed in the JSON, and 0-arg wire
       compatibility preserved for `SiliconSheep`).

---

## 4. Layer 2 — Composable Guards, Evidence & Waits

The packaged acceptance adapter (`siliconsheep.py`) checks ownership and
the optical request sequence above the RPC and volume transports.
`install_ownership.py` guards the lifetime of a packaged launch. Its existing
dependency on that adapter is the sole peer exception for this pair.
Neither may depend on the UI driver.

Automatic Finder comparisons on eligible sessions use the layer 1 `finder_memory.py` decoder
and the layer 2 `finder_shadow.py` evidence collector. The collector
operates on the owning session and returns a diagnostic record. It cannot
send input. Layer 3 Finder dispatch rechecks focus after sampling. The
runner still owns the independent outcome check. See the
[passive read controls](AGENT-API.md#compare-a-passive-finder-read-with-independent-evidence).


### `sse2e/guards.py` (Shipped: Wave 1 PR 1b, `#3543`)

Composable guard middleware evaluated around waits, actions, and shutdown judgements:

- Unifies five currently fragmented detectors behind a single ordered check pipeline:
  1. **Blocking modal alerts** (`sse2e/modal_alert.py`): structural `is_dialog` + clickable-button
     classifier (never relying solely on inferred `modality` / `modalActive`).
  2. **System / Notification Manager alerts** (`sse2e/system_alert.py`): `scan_nm_queue`
     (`NS_NM_QUEUE=1`, preferred because `[JIT-FASTPATH]` stays `LIVE`), `scan_nm` (`NS_NM_TRACE=1`
     when install/remove pairing is required), `scan_log` (`[APP] ... modal=1`), and
     `scan_snapshot`, honoring explicit `ALLOWLIST` / `NM_ALLOWLIST`.
  3. **Disk First Aid completed repair** (`sse2e/repair.py`): structural Done-button / text check
     plus `640x480` pHash fallback (reporting regression loudly if host-side dismissal fires when
     `NS_AUTO_CONFIRM_REPAIR` should have handled it).
  4. **Scheduled Software Update stall** (`sse2e/guest_software_update.py`): classifies a
     Shut Down stall with `Software Update Engine` witness as `UNMEASURED(guest-software-update-running)`.
  5. **`DSErrCode [$AF0]` transitions** (`[UI-AUTH]` / `boot.log` `$AF0` tokens): fail-closed on
     nonzero guest error transitions (`0002`, `0003`, `000a`, `000b`, etc., ignoring `0000 -> ffff`
     initialization).
- Middleware returns structured `GuardFinding` records and triggers `failure_bundle` capture on
  any fatal/refusal transition before raising.

### `sse2e/failure_bundle.py` (Shipped: Wave 1 PR 1b, `#3543`)

Standard, self-contained failure-bundle writer invoked on guard trips, wait timeouts, or assertion
failures. Each bundle is written to a fresh directory:

```text
<artifacts_dir>/failure-bundles/<timestamp>-<seq>-<step_slug>/
├── bundle.json       # required metadata & artifact index (schema below)
├── lease.json        # exact slot-lease receipt (emu_pid, start, rundir)
├── screenshot.png    # VNC framebuffer capture at failure (if VNC reachable)
├── uidump.txt        # Snapshot.render() ASCII dump (if snapshot readable)
├── snapshot.json     # raw Snapshot.raw JSON payload (if snapshot readable)
└── log_slice.txt     # [APP] and [DSErr] / DSErrCode lines from current run window
```

**`bundle.json` schema (`schema_version = 1`):**

```json
{
  "schema_version": 1,
  "created_at_utc": "2026-11-30T06:00:00Z",
  "step": "open_file_dialog",
  "reason": "timeout waiting for Save dialog",
  "verdict_class": "FAIL",
  "dserr": {
    "status": "clean",
    "codes": []
  },
  "lease": {
    "emu_pid": 12345,
    "start": "1732946400",
    "rundir": "/tmp/ss-slot-6/runs/...",
    "wrapper_pid": 12340,
    "label": "slot-6",
    "valid": true
  },
  "artifacts": {
    "screenshot": { "path": "screenshot.png", "present": true, "error": null },
    "uidump_text": { "path": "uidump.txt", "present": true, "error": null },
    "snapshot_json": { "path": "snapshot.json", "present": true, "error": null },
    "log_slice": { "path": "log_slice.txt", "present": true, "error": null },
    "lease_json": { "path": "lease.json", "present": true, "error": null }
  }
}
```

- Missing/unreachable sub-artifacts (e.g., if the emulator already exited or VNC timed out) must set
  `"present": false` and populate `"error"` with the reason — never fail the bundle writer itself or
  mask the primary error.
- `lease.json` preserves the exact `emu_pid`, `start`, and `rundir` token (plus optional
  `wrapper_pid`, `label`, and `valid`) so every failure artifact stays bound to one guest process.

### `sse2e/waits.py` (Shipped: Wave 1 PR 1b, `#3543`)

Bounded predicate and visual-region settle waits replacing `BLIND`, `ONESHOT`, and `LOGFLUSH`
`time.sleep` sites inventoried in [`READINESS-WAITS.md`](READINESS-WAITS.md):

- **Positive observables only:** wait on explicit predicates (`Snapshot` window/item/menu state,
  `[APP]` log transition cursor, host file/HTTP completion, or consecutive equal visual-region hashes
  for Carbon/framebuffer regions).
- **Refusal propagation:** lease loss (`LifecycleLeaseError`), guest process exit, or `guards.py`
  fatal findings fail immediately on the first poll instead of spinning to deadline.
- **Total deadline budget:** retries only missing/transient observations without resetting the outer
  deadline (`#1873`/`#1900` invariant).
- **Explicit `RESTORE` boundary (`READINESS-WAITS.md` §5):** Finder's spatial saved-window restore
  emits no guest completion event and can begin up to ~3 s after `[READY]`. Do **not** replace
  `RESTORE` fixed waits with a window-set stability heuristic ("no change yet" != "done"); keep
  explicit bounded `restore_settle()` waits scoped strictly to `RESTORE` sites until an in-band
  emulator restore observable exists.

---

## 5. Layer 3 — Semantic OS 9 UI Primitives & Inspection

### `sse2e/driver.py` (Shipped: Wave 2 PR 2a, `#3554`)

`UiDriver` facade unifying Layer 1 and Layer 2 for journeys and higher-level helpers:

- Binds one `GuestSession` (lease check on every snapshot/input edge), one snapshot transport
  (`NS_UI_DUMP_DIR` file-poll or `RPC_METHOD_UI_SNAPSHOT`), one `Vnc` client (with automatic
  `sync_guest_geometry()` scaling), `guards.py` middleware, `waits.py` predicates, `ocr.py`
  fallback, and `failure_bundle.py` capture on error.
- Exposes high-level actions (`snapshot()`, `wait_for(...)`, `click_item(...)`, `type_text(...)`,
  `key(...)`, `capture_region(...)`) without leaking raw `dump_dir` polling or manual reactor
  bookkeeping to Layer-4 journeys.

### `sse2e/menus.py` (Shipped: Wave 2 PR 2a, `#3554`)

Named menu, submenu, and popup selection — **never blind Y-index math**:

- **Command-key fast path:** checks `MenuItem.cmd_key` (only valid when `cmdChar > 0x20` per
  [`MENUBAR-READ-SPEC.md`](MENUBAR-READ-SPEC.md)) and `MenuItem.enabled` before dragging.
- **Live `MenuBar` bounds:** consumes Wave 1 PR 1c's `MenuBarHeader.lastRight` / per-menu
  `menuTitleRight` (derived from `menu[i+1].menuLeft` and `lastRight` for the rightmost menu),
  `submenus` array (entries inserted past `lastMenu`), and 4-byte item trailer (`iconOrScript`,
  `cmdChar`, non-submenu `markChar`, `style`) to compute exact title hit targets.
- **Closed-loop held selection:** uses `Vnc.held_menu_review_select()` (single authentic held-drag
  gesture with frame review while button 1 is down and safe origin-cancel on exception) for menus
  and submenus, ensuring coordinates match guest pixels via `sync_guest_geometry()`.
- **Drag path:** from the title straight down, then across. A diagonal path to a top row crosses the
  next menu title, which opens that menu and selects from it (seen live on 9.2.2: File > New Folder
  chose View > as Icons). `menu_title_drag` in `console-gesture-contract-v1.json` holds `RpcConsole`
  and MCP to this. The legacy `Vnc` transport still drags diagonally.
- **Shared row locator ([#343](https://github.com/khawkins98/SheepStation/issues/343)):** rows are
  measured in the captured frame, never estimated. `SheepStation/core/src/driver/menu.rs` does it for
  the harness and for MCP. `sse2e/shared_driver.py` loads it from a library that every target using
  the e2e venv builds first; by hand, run `make -C SheepShaver driver-lib` (needs `cargo`). A
  missing or stale library is an error before a button is pressed, and is never reported as a guest failure. To compare another
  build, name it in `NS_SHARED_DRIVER_LIB`.
- **Generalized popup CDEF driver:** drives classic Popup Menu controls using `Item.rect`,
  `Item.popup` (`PopupInventory`), and visual/readback convergence (replacing per-runner popup
  loops such as `run_hilite_persistence.py` index clicking).

### `sse2e/finder.py` (Shipped: Wave 2 PR 2b, `#3553`)

Control-Strip-aware Finder navigation and transition-safe application lifecycle:

- Opens volumes, nested folders, and applications by name using live `Snapshot` front-window
  checks (never blind `time.sleep` after `Cmd-O`), tolerating Finder's transient zero-sized utility
  windows and avoiding the Control Strip bar region during desktop/window clicks.
- Provides transition-safe quit convergence (`Cmd-Q`, modal save/discard handling via Layer 2/3,
  and consecutive-frame front-app settlement matching `sse2e/drive.py`'s `_await_front_app`
  invariant so single spurious `Finder` idle frames cannot false-pass).

### `sse2e/file_dialog.py` (Shipped: Wave 2 PR 2b, `#3553`)

Reusable `StandardFile` and Navigation Services Open & Save helper:

- Locates dialog fields/buttons structurally (`uidump.find_item(..., actionable=True)`), navigates
  volumes/folders, types filenames with ADB-safe pacing, confirms Save/Open/Replace/Don't Save
  sub-modals, and waits for dialog dismissal (`wait_window_absent`) + target convergence.

### `sse2e/ocr.py` & Dev Inspection CLI (Shipped: Wave 2 PR 2c, `#3551`)

- **Confirm-never-refute contract (shipped):** `sse2e/ocr.py` is the sole permitted caller of
  `tesseract` (enforced by `tests/test_ocr_policy.py`). A matching reading may corroborate a
  witness; a mismatch or missing binary raises `OcrUnmeasured` / `OcrUnavailable`, which runners
  must score `INCONCLUSIVE`, never `FAIL`.
- **Wave 2 PR 2c additions (`#3551`):** structured Carbon/region-change OCR helpers (crop/delta-region
  OCR bounded by `waits.py`) plus the read-only `inspect_ui.py` (`sse2e/inspect_ui.py`) developer
  inspection CLI combining `uidump.render()` with an annotated PNG overlay showing window/item rects
  and live `MenuBar` bounds.

---

## 6. Layer 4 — Typed Journey Composition

### `sse2e/journey.py` (Shipped: Wave 3 PR 3a, `#3557`)

- Composable, typed Python journey runner (~30–60 line journeys written in plain Python over
  `GuestSession`, `UiDriver`, and Layer-3 primitives).
- **No custom YAML or DSL parser:** journeys remain normal typed Python functions/steps so IDE
  typechecking, `pyflakes` (`tests/test_runner_undefined_names.py`), and stack traces stay direct.
- **Offline unit-testable with fakes:** journeys execute against fake `GuestSession` / transport /
  `Vnc` doubles under `NS_E2E_OFFLINE=1` (`make e2e-test`, `tools/gates.sh e2e-offline`) with zero
  emulator or proprietary media dependencies.
- **Migrations & `app_runner.py` reference template (`#3557`–`#3579`):** `run_newworld_workload.py`
  migrated in PR 3a (`#3557`); `run_apps_922.py`, `run_appleworks_smoke.py`, and `run_net_fetch_922.py`
  (alongside `sse2e/audio_receipt.py`) migrated in PR 3b (`#3559`); `run_photoshop_smoke.py`
  migrated in PR 3c (`#3561`); and `run_audion_workload.py` serves as the declarative
  `sse2e/app_runner.py` (`AppWorkloadSpec`, `run_app_workload`, `run_app_cli`) reference template
  (`#3579`) composing `altivec_census.py`, `hfs_extract.py`, `audio_receipt.py`,
  `menus.wait_for_menu_ready`, and `app_ui.py` (`dismiss_startup_dialogs`, `wait_progress_complete`).
  `app_runner.py` maintains a strict one-way `app_runner -> journey` dependency, executes
  `if jres.ok: sess.shutdown()`, and records `dserr`, `vm_policy`, and `fast_path.receipts(..., runner=...)`
  on both PASS and FAIL. OldWorld `run_workload.py` and `run_native_atapi_install.py`'s ~4,210 LOC
  of 9.2.1 single-step inspection modes stay intact behind thin backwards-compatible shims.

## Inspection and input boundaries (#289)

Layer 1 exposes the typed optional selection read and the qualified UIDump
owner recheck. Layer 3 combines separately sampled observations in
`inspect_ui.inspect_rpc`. A mixed record inherits cooperative trust.
`finder.open_item` and `open_app` retain independent outcome checks.
`dispatch_open` serves short-lived probes whose caller owns the completion
witness. Eligible developer sessions sample Finder memory during guarded
Opens by default. Timed and reference sessions opt out. The inspector's
`--selection` uses the separate experimental Guest Agent. Neither source
can establish success. See the [automatic read policy](AGENT-API.md#compare-a-passive-finder-read-with-independent-evidence)
and [diagnostic protocol](../../docs/dev/GUEST-AGENT-DESIGN.md).
