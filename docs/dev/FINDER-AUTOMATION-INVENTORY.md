# Finder automation migration inventory

Baseline [a687fb497](https://github.com/khawkins98/SheepStation/tree/a687fb497), 28 December 2026. **Static review for #289.** No migration or live qualification is claimed. Use the rows below as the starting checklist. Record the replacement or exception, PR, configuration, successful control and negative control per workflow.

## Coverage

Of 84 tracked Python E2E runners, **43** contain direct markers. Twenty use only helper calls in this scan, 18 mix helpers with literal Cmd-O arguments, and five contain only the literal form. Another **12** delegate to relevant code, sometimes conditionally. That leaves **29** to triage, including reference runs and workflows that may never open a Finder item. Outside those runners the scan found seven helper or support files and nine Python tools. The packaged WebView suite has four more raw keycode sites.

These are review candidates. A marker does not establish that the call is blind or even runs in Finder. For instance, [bench suite lines 761 and 768](https://github.com/khawkins98/SheepStation/blob/a687fb497/SheepShaver/e2e/run_bench_suite.py#L758-L774) open Photoshop from Finder and then invoke Open inside Photoshop. Use this pair to test the proposed regression check.

## Suggested landing order and checks

- [ ] **Separate the two shared paths.** Exercise both `sse2e/finder.py` (folder and app) and `sse2e/uidump.py` (fire-and-forget and retry). [The existing smoke](https://github.com/khawkins98/SheepStation/blob/a687fb497/SheepShaver/e2e/run_finder_open_smoke.py#L99-L124) closes a window, opens it and rejects a nonexistent name. Reuse those controls and add a same-title window already open, a suppressed Open and focus lost before dispatch. Verify the fresh target independently. Keep the optional agent out of verdicts.
- [ ] **Start with one direct and one mixed runner.** Review CarbonLib's four typed opens and network fetch's browser launch. Preserve the latter's log cursor immediately before dispatch. Require a new matching window or process and stop on an unexpected modal. Audit the legacy scenario driver even if the modern journey passes.
- [ ] **Consolidate repeated setup.** Six hosted OpenGL sites, the API GL installer and the OpenGL correctness tool each have a 0.7 s wait before Cmd-O. Share the readiness and failure checks while retaining different end conditions for installers, short-lived probes and persistent apps. All six API compatibility runners also catch FinderOpenError and send Return then Escape. Inject an unrelated dialog and require no confirmation without identifying the intended dialog.
- [ ] **Preserve stronger local checks.** Keep game census parent WindowPtr checks and modifier cleanup. The file mapping probe has no window by design, so keep its stopped-disk receipt. Preserve Photoshop's Cmd-O measurement boundary, audio pre-play interval and input fidelity tests. Compare before and after without adding instrumentation to timed intervals.
- [ ] **Include packaged and ad hoc paths.** [WebView smoke](https://github.com/khawkins98/SheepStation/blob/a687fb497/SheepStation/test/webview/specs/smoke.spec.ts) sends command plus 0x1f at 1845 (Exchange), 2232 (optical), 4516 (Software Center) and 4534 (Firefox). Preserve SDL input, paired key and foreground checks where present. Test wrong ownership and stale log entries. For the inspector, reconcile `AGENT-API.md` line 285 with `sse2e/inspect_ui.py` lines 721-742. Test authorized native overlays without VNC, offline input and explicit refusal for an unowned session.
- [ ] **Finish classification before retirement.** Trace remaining entry points and conditional branches. Audit dynamic chords, menu shortcuts, coordinate interactions, shell wrappers and application-specific waits separately. Recheck direct and inherited paths after each migration. Keep the inventory open until every workflow has a disposition and relevant evidence.

<details><summary>Python call sites by file and line (59 files)</summary>

Paths relative to SheepShaver. Scan tracked Python under e2e and tools, excluding tests directories and test_ files. Visit Python AST calls, matching the final function name against `open_item`, `open_app`, `open_path`, `open_folder`, `open_volume`, `finder_open`, `finder_open_and_wait`, or any positional argument equal to the literal `super-o` (shown as chord). Lines refer to the call start. This is a lexical screen with no runtime reachability inference.

| File | Calls and lines |
|---|---|
| `e2e/run_appleworks_install.py` | `uidump.finder_open@46 uidump.finder_open_and_wait@55` |
| `e2e/run_appleworks_smoke.py` | `uidump.finder_open@182 finder_mod.open_path@201` |
| `e2e/run_apps_922.py` | `uidump.finder_open@490 chord@860,1084 finder_mod.open_path@1051 finder_mod.open_app@1496` |
| `e2e/run_ati_pixel_witness.py` | `finder_mod.open_app@318` |
| `e2e/run_audion_workload.py` | `ctx.finder.open_path@189 ctx.finder.open_app@212` |
| `e2e/run_bench_suite.py` | `ctx.finder.open_volume@284,391 chord@396,533,668,761,768,861 ctx.finder.open_path@465,599,663,758,858 ctx.finder.open_folder@466 ctx.finder.open_app@468,600` |
| `e2e/run_carbonlib_install.py` | `chord@112,113,121,125` |
| `e2e/run_cinebench_ab.py` | `chord@338,344,350` |
| `e2e/run_display_baseline.py` | `finder.open_path@800,965,1168 finder.open_folder@896 chord@975 finder.open_app@1178` |
| `e2e/run_display_mode_matrix.py` | `finder.open_path@464,497 chord@474` |
| `e2e/run_fc_discover.py` | `chord@101,107` |
| `e2e/run_finder_open_smoke.py` | `uidump.finder_open_and_wait@107,118` |
| `e2e/run_fractal_carbon_workload.py` | `fndr.open_path@397 fndr.open_app@403` |
| `e2e/run_guest_layout_fidelity.py` | `uidump.finder_open_and_wait@69,73` |
| `e2e/run_host_opengl_pixel.py` | `finder.open_path@174 chord@180` |
| `e2e/run_input_ux_922.py` | `finder_ui.open_path@902 chord@909` |
| `e2e/run_isa_conformance.py` | `finder_mod.open_app@434` |
| `e2e/run_mixedmode_live_922.py` | `finder.open_path@270 finder.open_app@276` |
| `e2e/run_native_atapi_install.py` | `installer.finder_open_and_wait@713,2259,2261,2490` |
| `e2e/run_native_gestures_922.py` | `finder_ui.open_path@191 chord@198` |
| `e2e/run_net_fetch_922.py` | `chord@737 finder_mod.open_item@355` |
| `e2e/run_net_vde_922.py` | `uidump.finder_open@243 finder_ui.open_item@240` |
| `e2e/run_net_vde_recovery_922.py` | `finder_ui.open_path@339 chord@346` |
| `e2e/run_newworld_922_coexistence.py` | `finder.open_volume@557,642` |
| `e2e/run_newworld_benchmark.py` | `chord@81,98` |
| `e2e/run_newworld_persistence.py` | `uidump.finder_open_and_wait@76,87` |
| `e2e/run_newworld_virtual_memory.py` | `uidump.finder_open@479,557 uidump.finder_open_and_wait@520,578,1709` |
| `e2e/run_newworld_workload.py` | `chord@188,260,447 finder_mod.open_path@424 finder_mod.open_folder@433` |
| `e2e/run_photoshop_smoke.py` | `chord@843` |
| `e2e/run_powerbook_battery_check.py` | `uidump.finder_open_and_wait@244,245,248,251,271,272,275 chord@283` |
| `e2e/run_printer_922.py` | `finder_mod.open_path@175 chord@305` |
| `e2e/run_qd_accel_suite.py` | `finder.open_path@705,967,1266,1644 finder.open_app@715,1654 chord@1276` |
| `e2e/run_qd_dispatch_probe.py` | `finder.open_path@404,432,510,670 chord@414` |
| `e2e/run_qd_pattern_measure_922.py` | `finder.open_path@268 finder.open_app@278` |
| `e2e/run_quake3_demo.py` | `finder.open_path@434 chord@445 finder.open_app@450` |
| `e2e/run_sheepssl_922.py` | `chord@656 finder_mod.open_item@650` |
| `e2e/run_sheepstation_hosted_opengl.py` | `finder.open_path@1020,1148,1275,1517,1668,1828 chord@1030,1158,1285,1528,1679,1839` |
| `e2e/run_sheepstation_w3_qualification.py` | `finder.open_path@562,2415,2429,2633,2795,2944 finder.open_app@572 installer.finder_open_and_wait@959 chord@2643,2806,2954` |
| `e2e/run_siliconsheep_exchange_disk.py` | `installer.finder_open_and_wait@580,582,692` |
| `e2e/run_siliconsheep_install.py` | `uidump.finder_open_and_wait@800 finder_open_and_wait@2114,2116,2226,2241` |
| `e2e/run_siliconsheep_optical.py` | `installer.finder_open_and_wait@192` |
| `e2e/run_siliconsheep_shared_folder.py` | `installer.finder_open_and_wait@151` |
| `e2e/run_software_stage.py` | `installer.finder_open_and_wait@475 uidump.finder_open@214` |
| `e2e/sse2e/finder.py` | `open_item@1393,1398,1462,2143 chord@1328,1591 open_path@1554,2152 open_volume@2146 open_folder@2149 open_app@2155` |
| `e2e/sse2e/hilite.py` | `uidump.finder_open_and_wait@1170` |
| `e2e/sse2e/photoshop_finder.py` | `chord@423,894,1175,1320 _s().uidump.finder_open@1337` |
| `e2e/sse2e/photoshop_workload.py` | `chord@1767,1828` |
| `e2e/sse2e/scenario.py` | `chord@926,950` |
| `e2e/sse2e/uidump.py` | `chord@1093 finder_open@1384,1568` |
| `e2e/vde_guest_ui.py` | `chord@77 uidump.finder_open_and_wait@67` |
| `tools/api-compat/run_anchor_b_contracts_922.py` | `finder.open_path@170 finder.open_app@176` |
| `tools/api-compat/run_eventmgr_live_922.py` | `finder.open_path@135 finder.open_app@141` |
| `tools/api-compat/run_filemgr_live_922.py` | `finder.open_path@127 finder.open_app@133` |
| `tools/api-compat/run_gl_live_922.py` | `finder.open_path@159,264 finder.open_app@165 chord@274` |
| `tools/api-compat/run_live_922.py` | `finder.open_path@144 finder.open_app@150` |
| `tools/api-compat/run_sound_live_922.py` | `finder.open_path@172 finder.open_app@178` |
| `tools/diagnostics/ss-rage128ps-game-census.py` | `chord@1911` |
| `tools/guest-file-mapping-probe/run_acceptance.py` | `uidump.finder_open_and_wait@442,626,629,632,879,881,884 uidump.finder_open@639,891,1286` |
| `tools/guest-testbench/run_opengl_correctness_922.py` | `finder.open_path@214 chord@225` |

</details>

<details><summary>Delegated paths and remaining E2E runners</summary>

| Caller | Line and route to verify |
|---|---|
| `e2e/run_appleworks_ab.py` | 135 to appleworks_smoke |
| `e2e/run_german_kchr_922.py` | 366 to input_ux_922 launch from TestOut |
| `e2e/run_golden_path.py` | 120-122 to native_atapi_install and siliconsheep_shared_folder |
| `e2e/run_hilite_persistence.py` | 71,229 to sse2e/hilite.py 1583,1170 |
| `e2e/run_installer_canary.py` | 91 to native_atapi_install copy-phase-only (Mac OS Install at 2490 precedes the 2513 branch) |
| `e2e/run_newworld_audio.py` | 387 to newworld_workload legacy launch at 324-354 |
| `e2e/run_nvram.py` | 94,144,356 to Appearance via hilite |
| `e2e/run_photoshop_ab.py` | 185 to photoshop_smoke |
| `e2e/run_siliconsheep_webview.py` | 90,118 to installer and shared folder |
| `e2e/run_uidump_live_items.py` | 512 to native_atapi_install |
| `e2e/run_workload.py` | 85 to sse2e/scenario.py 926,950 |
| `e2e/run_wp3_stage1.py` | 432 to apps_922 SimpleText activity |
| `e2e/run_rage128ps_metal_ab.py` | 39,786 launches Deus Ex through the game census. The old path missed the diagnostics directory. The inventory workstream fixed the path and added a driver existence test. Keep setup outside the frame pacing sample. |
| `e2e/run_webview_variation.py` | 66-67,233 select the console-exchange and console-optical WebView phases through WDIO. The import qualification at 172 only prepares the desktop. |

</details>

## Migration ledger for [#289](https://github.com/khawkins98/SheepStation/issues/289)

The inventory workstream rechecked the baseline against `466bf192e`. **43 direct,
14 delegated, 27 without a Finder Open of their own** account for all 84 tracked
`SheepShaver/e2e/run_*.py` files. The tables above preserve the original source
locations. The rows below supply dispositions, owners and controls for those
locations. All batches belong to the single guest-observability PR. Until a
row links a live result, its status is **static review only, live UNMEASURED**.
Each delegated entry follows its named callee's batch, including negative
controls. An inherited change is pending verification until exercised by that
caller.

### Workflows with Open

Names omit `run_` and `.py`. The two shared APIs apply to every named helper
call above. Mixed workflows also need review of their local dispatches.

| Workstream | Workflow or module | Mechanism and intended replacement | Required evidence or protected boundary |
|---|---|---|---|
| Shared | sse2e/finder, uidump, finder_open_smoke | Type-to-select and settle, then Open. Recheck Finder focus and front parent where observable, reject blockers and require a fresh transition for waits. | Closed target opens. Same-title stale window, wrong parent, dropped Open and modal must fail independently. |
| Product | appleworks_install, appleworks_smoke, apps_922, mixedmode_live_922, isa_conformance | Shared helpers and pointer-checked typing. Preserve exact window checks and wait for app or expected installer UI. | Wrong foreground must stop dispatch. Require each app's own result or readback. |
| Product | carbonlib_install, native_atapi_install, siliconsheep_install, siliconsheep_exchange_disk, siliconsheep_optical, siliconsheep_shared_folder, software_stage | Replace timed folder navigation with observed transitions. Reuse installer wrapper. | Check installer identity before accepting controls. Copy and remount need independent data witnesses. Optical selection fallback at siliconsheep_install:226 remains ambiguous and needs its own visual check. |
| Product | powerbook_battery_check, newworld_persistence, newworld_virtual_memory, newworld_922_coexistence, sse2e/hilite | Check panel, volume or Appearance before input. Retain menu verification for selection-only at coexistence:339. | Exercise wrong volume and verify panel state after reboot where applicable. A desktop menu alone cannot identify selection. |
| Network | net_fetch_922, net_vde_922, net_vde_recovery_922, printer_922, sheepssl_922, vde_guest_ui | Typed browser, utility or probe launch. Check Finder before dispatch and preserve fresh log cursor immediately before input. | Reject stale APP lines and unexpected dialogs. Keep fetch, recovery and spool receipts. |
| Devices | guest_layout_fidelity, input_ux_922, native_gestures_922 | Harden TestOut launch only. | Keep physical keys, gestures and their delivery witnesses intact. |
| Graphics | ati_pixel_witness, display_baseline, display_mode_matrix, host_opengl_pixel, qd_accel_suite, qd_dispatch_probe, qd_pattern_measure_922, sheepstation_hosted_opengl, sheepstation_w3_qualification | Shared navigation plus raw installer and probe starts. Consolidate common pre-dispatch checks across the six hosted launches. | Require new per-probe output for short-lived apps. Check installer UI separately. Keep pixel tests and VM seed parity. |
| Workloads | audion_workload, bench_suite, cinebench_ab, fc_discover, fractal_carbon_workload, newworld_benchmark, newworld_workload, quake3_demo, sse2e/scenario | Check setup before timing. Include legacy VNC launch and modern journey. | Preserve audio pre-play interval, launch timers and external render checks. bench_suite:761 launches Photoshop, 768 is Photoshop's own Open and needs its dialog. |
| Workloads | photoshop_smoke, sse2e/photoshop_finder, sse2e/photoshop_workload | Check restored Finder parent before launching. Preserve WindowPtr binding. | No added probes between open_started and first modal. photoshop_workload:1828 opens an image inside Photoshop. Verify its Open dialog. photoshop_finder:951 records evidence only. |
| Tooling | All six tools/api-compat entries above, tools/guest-testbench/run_opengl_correctness_922 | Share tested setup for GL and application starts. Refuse generic Return/Escape recovery on unidentified UI. | Inject unrelated dialog, retain per-suite independent reports. |
| Tooling | tools/diagnostics/ss-rage128ps-game-census, tools/guest-file-mapping-probe/run_acceptance | Keep stronger parent and modifier guards, reuse shared checks for navigation. | Reject wrong parent. No visible window for mapping probe, require stopped-disk receipt. |
| WebView | SheepStation/test/webview/specs/smoke.spec.ts at the four lines above | Preserve paired SDL input and check guest ownership on Exchange, optical and UnClassic. | Reject stale logs, check mounted-volume window or copy, Software Center catalog and Firefox pixels. |

### Other runner dispositions

These rows are exceptions to Finder Open migration. Each retains its own
control or delegates responsibility at the specified boundary.

| Workstream | Runner | Source evidence and reason |
|---|---|---|
| Lifecycle | ati_video, audio_922, newworld | Finder readiness and frame or audio observations, then shutdown. audio_922:184 invokes newworld. No item launch. |
| Lifecycle | disk_repair, installed_target_check, siliconsheep_import | Repair confirmation, post-READY health and import/restart verification. installed_target_check:664 is an observation interval. Injected observers such as nvram have separate rows. |
| Lifecycle | pram_roundtrip, smoke, uidump_smoke | scenario.run_lifecycle or boot snapshot. Keep shutdown and persistence witnesses. |
| Storage | extfs_restore, work_disk_restore, newclassic_volumes, writable_volumes, volume_rust_client, hle_disk | Snapshot, file/volume RPC or disk driver probes. Inspect guest I/O, volume enumeration and restore receipts. Importing runner helpers does not execute their launches. |
| Input | input_at_failure, pointer_transport, layout_fidelity, modifier_fidelity | Delivery itself is measured. Preserve pointer sweep, paired KeyY/keysym traces and Cmd-N modifier test. modifier_fidelity:69 checks Finder menu ownership. |
| Reference | qemu_922_visual_route, qemu_memory_persistence, qemu_q1a_feasibility | Independent QEMU visual and injected navigator routes. Retain operator frame acceptance and persistence witnesses. No SheepStation RPC. |
| Shared | phase_attempt | Executes supplied command through phase_attempt.run_phase. Evaluate the child workflow, preserve attempt receipts. |
| Shared | newworld_restart | _finder_restart checks the enabled Special menu and geometry before guest input. Keep same-PID restart witness. |
| Workloads | benchmark, uidump_live_speedometer, uidump_live_shutdown | Speedometer starts automatically or the system presents shutdown. Keep modal controls and independent pixel tests. scenario.run_benchmark is separate from scenario.run_workload. |

### Regression check and limits

Run `python3 -m pytest tests/test_finder_open_inventory.py` from
`SheepShaver/e2e` with the harness environment. The inventory test compares
raw shortcut counts per Python function and WebView file, including assignments
and keyword arguments. Remove retired entries and document each addition
here. Fixtures separate Finder launch from in-app Open and intentional input.
The Metal driver existence case is in `tests/test_run_rage128ps_metal_ab.py`.

This guard covers tracked Python under e2e and tools (excluding test files)
and WebView TypeScript command plus 0x1f or 31. It cannot infer runtime string
construction, a substitution within one function, UI ownership or delivery.
Review dynamic shortcuts separately. The current menu helper derives the key
from menu metadata and the mapping probe at 945 derives Restart. Shell wrapper
search found no literal Open chord. Review coordinate and pacing changes
against [readiness waits](../../SheepShaver/e2e/READINESS-WAITS.md).
