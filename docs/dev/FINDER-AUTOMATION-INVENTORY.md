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
| `e2e/run_installer_canary.py` | 91 to native_atapi_install copy-phase-only (verify branch) |
| `e2e/run_newworld_audio.py` | 387 to newworld_workload legacy launch at 324-354 |
| `e2e/run_nvram.py` | 94,144,356 to Appearance via hilite |
| `e2e/run_photoshop_ab.py` | 185 to photoshop_smoke |
| `e2e/run_siliconsheep_webview.py` | 90,118 to installer and shared folder |
| `e2e/run_uidump_live_items.py` | 512 to native_atapi_install |
| `e2e/run_workload.py` | 85 to sse2e/scenario.py 926,950 |
| `e2e/run_wp3_stage1.py` | 432 to apps_922 SimpleText activity |

Still to classify under `SheepShaver/e2e/`

`run_ati_video.py`, `run_audio_922.py`, `run_benchmark.py`, `run_disk_repair.py`, `run_extfs_restore.py`, `run_hle_disk.py`, `run_input_at_failure.py`, `run_installed_target_check.py`, `run_layout_fidelity.py`, `run_modifier_fidelity.py`, `run_newclassic_volumes.py`, `run_newworld.py`, `run_newworld_restart.py`, `run_phase_attempt.py`, `run_pointer_transport.py`, `run_pram_roundtrip.py`, `run_qemu_922_visual_route.py`, `run_qemu_memory_persistence.py`, `run_qemu_q1a_feasibility.py`, `run_rage128ps_metal_ab.py`, `run_siliconsheep_import.py`, `run_smoke.py`, `run_uidump_live_shutdown.py`, `run_uidump_live_speedometer.py`, `run_uidump_smoke.py`, `run_volume_rust_client.py`, `run_webview_variation.py`, `run_work_disk_restore.py`, `run_writable_volumes.py`.

</details>
