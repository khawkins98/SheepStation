# Finder automation migration inventory

[Tracker #289](https://github.com/khawkins98/SheepStation/issues/289) ·
[Current defaults and exclusions](#automatic-finder-evidence) ·
[Implementation ledger](#migration-ledger-for-289) ·
[Follow-up dispatch review](#follow-up-dispatch-review) ·
[Launch qualification](#launch-qualification-after-294)

## Original review scope

The [initial inventory](https://github.com/khawkins98/SheepStation/issues/289#issuecomment-8151902847)
at [a687fb497](https://github.com/khawkins98/SheepStation/tree/a687fb497) found
43 direct runners (20 helper-only, 18 mixed and five literal-only), 12 delegates
and 29 to trace. Two of the 29 also delegate. The original Python line numbers
below are for finding old behaviour, including retired code. A literal shortcut
can also operate inside an app, as in [Photoshop launch and document Open](https://github.com/khawkins98/SheepStation/blob/a687fb497/SheepShaver/e2e/run_bench_suite.py#L758-L774).
The four original [WebView calls](https://github.com/khawkins98/SheepStation/blob/a687fb497/SheepStation/test/webview/specs/smoke.spec.ts)
were at 1845, 2232, 4516 and 4534.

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

| Caller | Line and conditional route |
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

This is a source review against `466bf192e`. **43 direct,
14 delegated, 27 without a Finder Open of their own** account for all 84 tracked
`SheepShaver/e2e/run_*.py` files. The baseline AST scan matched all 59 original
Python files, including seven support modules and nine tools. The integrated
diff edits 31 of the 43 direct runners and one delegate (Metal A/B). Code
changes alone cannot verify the other 13 delegates or the 12 unchanged direct
runners. The new observation probe is an additional diagnostic.

Each row names the responsible workstream. **Changed** means the caller changed.
**Inherited** means the caller still uses a shared helper. **Retained** identifies
a local check or protected measurement boundary. **Pending** identifies work
still open on #289. Delegates follow the corresponding callee's row. Unless a
separate live receipt identifies the caller and arm, both the positive and
negative live comparisons remain **UNMEASURED**. Test references identify
offline cases to run, without claiming their results on this integration tip.
Use the same medium, profile, VM policy, actual VM state and input transport for
each comparison. Keep the final PR and evidence links together on #289.

### Workflows with Open

Names omit `run_` and `.py`. Test names omit `SheepShaver/e2e/tests/test_`
and `.py` unless another directory is given. Source links point into the same
checkout. The original call-site table above lists each launch, wait or shortcut.

| Workstream | Workflow | Implementation and controls | Offline evidence and outstanding checks |
|---|---|---|---|
| Shared | [finder](../../SheepShaver/e2e/sse2e/finder.py) | **Changed**. `_dispatch` samples the active parent before and after typing, checks pointer, owner or Finder menu, nonce and ticks, and takes an optional log cursor immediately before Open. `dispatch_open` leaves outcome verification to callers. `open_item(reopen=True)` requires a transition. | [finder tests](../../SheepShaver/e2e/tests/test_finder.py) exercise lost focus, ambiguous context, a temporary utility window, wrong app and an unchanged same-title target. A matching title without `reopen` may intentionally return an existing window. |
| Shared | [uidump](../../SheepShaver/e2e/sse2e/uidump.py), finder_open_smoke | **Changed**. Qualified waits and container reissues call `_confirm_open_context`. Smoke now checks the clicked pointer before Close and waits for absence, then checks real and missing targets. | `uidump_foreground`, `finder_open_reissue`, `success_shutdown`. Plain waits still lack the qualified recheck. The smoke's missing-item control differs from suppressing Open. |
| Product | appleworks_smoke, apps_922, mixedmode_live_922 | **Changed**. AppleWorks folder and app plus Sound use dispatch-time cursors. SimpleText keeps pointer-bound input and records the Open boundary. MixedMode now requires its application UI. | `appleworks_smoke`, `apps_922`, `wp3_stage1`. Recheck a missing folder, stale APP event and unrelated modal on each affected journey. |
| Product | [carbonlib_install](https://github.com/khawkins98/SheepStation/blob/88e7e884a/SheepShaver/e2e/run_carbonlib_install.py), powerbook_battery_check | **Changed**. CarbonLib verifies volumes, owner and live buttons. Its custom empty non-dialog installer panel still receives Return and a repaint allowance. PowerBook reuses the observed System Folder for both panels, checks Apple Menu Items as parent and requires a fresh PMU reset before desktop readiness. | `carbonlib_install` rejects stale panels and wrong buttons. `uidump_foreground` covers sleep recovery. Confirm installer completion and persistence independently. |
| Product | siliconsheep_install, siliconsheep_exchange_disk, siliconsheep_shared_folder, siliconsheep_optical, native_atapi_install | **Inherited**, conditional on `uidump.foreground_snapshots()`. Exchange and shared folder enter that scope explicitly. The installer wrapper forwards to `finder_open_and_wait`. An armed environment alone does not establish a qualified read. | `shared_folder_convergence`, `native_atapi_install`, `installer_canary`. Verify authority for each route, copy, remount and wrong sibling. The installer optical selection fallback at 226 can match a namesake HDD. |
| Product | isa_conformance, newworld_922_coexistence, newworld_persistence, sse2e/hilite | **Inherited**. ISA and coexistence call Finder helpers. Persistence and Appearance depend on UIDump. Coexistence:339 observes desktop menu state after typing without identifying selection. | `persistence`, `hilite_persistence`. Check wrong volume, actual document readback and the selected colour after reboot. |
| Network | net_fetch_922 | **Changed**. Use literal slash on the native transport. [launch_ie5](../../SheepShaver/e2e/run_net_fetch_922.py) already compares qualified owners, window pointers, ticks and nonces around selection and takes the log cursor at Cmd-O. Its folder helper inherits the shared change. | `net_fetch_922` exercises qualified navigation, launch and persistent snapshot refusal. Verify the fetch and exclude a stale browser event. |
| Network | net_vde_recovery_922, printer_922, sheepssl_922, vde_guest_ui | **Changed**. OtNet, Setup, Netscape and VDE launches use guarded dispatch. Printer identifies the live Print Test Page button and result dialog. | `net_vde_recovery_922`, `printer_922`, `sheepssl_922`. Check wrong controls and retain recovery, spool and network receipts. |
| Devices | input_ux_922, native_gestures_922, guest_layout_fidelity | **Changed** TestOut launch in the first two. **Changed** guest layout uses native ADB, guarded Desktop and UIDump waits. Keep physical gestures and actual keyboard output as the subjects of the tests. | `input_ux_922`, `success_shutdown`. Exercise lost input and check the guest-written filenames on the layout arm. |
| Graphics | display_baseline, display_mode_matrix, host_opengl_pixel, qd_accel_suite, qd_dispatch_probe, qd_pattern_measure_922, sheepstation_hosted_opengl, sheepstation_w3_qualification | **Changed**. Six hosted launches, W3, Memory setup and short-lived probes now use guarded dispatch or named app readiness. **Inherited** for ati_pixel_witness. | `display_mode_dispatch` checks delivery and stale log rejection. `qd_accel_contracts` covers QD contracts. Still require a fresh per-probe receipt, exact installer UI and independent pixel evidence. |
| Workloads | bench_suite, cinebench_ab, fc_discover, newworld_benchmark, quake3_demo, sse2e/scenario | **Changed**. Shared CINEBENCH setup, iMovie same-title reopen, exact E2E Apps volume and guarded application dispatch. CINEBENCH binds the launch lease. **Inherited** for audion_workload and fractal_carbon_workload. | `bench_suite`, `cinebench_lease`, `success_shutdown`, `workload_front_window`, `quake3_demo`. Verify render and audio results separately. Measure any extra host lease-check cost during frame polling. |
| Workloads | newworld_workload, photoshop_smoke, sse2e/photoshop_finder, sse2e/photoshop_workload | **Changed**. Legacy and journey paths check Finder before timed typing and set cursors at Open. Photoshop checks the folder before profiling. **Retained** dispatch within measured intervals, private Unix and VM-on guards, and document Open inside Photoshop. | `newworld_workload`, `workload_pinball_snapshot_retry`, `photoshop_finder_open`. Check dropped input without shifting the audio pre-play interval or first-modal boundary. The VM-on evidence dictionary also contains a shortcut literal. |
| Tooling | [API compatibility](../../SheepShaver/tools/api-compat/) (all six), guest-testbench/run_opengl_correctness_922 | **Changed**. Removed blanket Return/Escape after launch failures. GL installation and correctness launches use guarded dispatch. | `SheepShaver/tools/tests/test_api_compat*.py` and `test_opengl_correctness.py` cover result parsing and correctness. Exercise unrelated dialogs on each runner. |
| Tooling | diagnostics/ss-rage128ps-game-census, rage128ps_metal_ab | **Retained** parent WindowPtr verification, scaled pacing and modifier release. **Changed** Metal's stale census script path. | `run_rage128ps_metal_ab` and `SheepShaver/tools/tests/test_rage128ps_census_guest_exit.py`. See the [live comparisons](#live-comparisons-after-312) for displaced parents and namesakes. The cursor now precedes Open. |
| WebView | [smoke.spec.ts](../../SheepStation/test/webview/specs/smoke.spec.ts) | **Changed**. Exchange, optical, the UnClassic volume, Software Center and Firefox share `openFromFinder`. `finderContext` checks parent, pointer, qualified ownership, nonce and ticks. Exchange and optical slice logs at dispatch. Duplicate and Eject recheck context. | [guest-ui-snapshot.test.ts](../../SheepStation/test/webview/guest-ui-snapshot.test.ts) tests the guard. Verify paired SDL keys, wrong ownership, stale logs, copy, mount and application pixels in packaged runs. |

### Follow-up dispatch review

Nine baseline calls used bare `uidump.finder_open`. Eight moved to guarded
dispatch. The remaining call supports legacy configurations. See the follow-up comparisons below for the measured paths.

| Workstream | Baseline source under SheepShaver | Implementation and evidence |
|---|---|---|
| Product | e2e/run_appleworks_install.py:46, e2e/run_software_stage.py:214 | **Changed**. Require the active parent. Reset optical and launch cursors for staged software. See test_finder_dispatch_consumers and test_appleworks_install. |
| Network | e2e/run_net_vde_922.py:243 | **Changed**. Guard AppleTalk and retain the modeless Connect via witness. See test_net_vde_922. |
| Product | e2e/run_newworld_virtual_memory.py:479,557 | **Changed**. Bind to the System Folder or Control Panels pointer under the existing deadline. See test_newworld_virtual_memory. |
| Workloads | e2e/sse2e/photoshop_finder.py:1366 | **Changed**. Guard the VM-on and foreground-enabled paths. Legacy navigation without qualified menus retains leased keys and the subsequent front-window wait. See the 9.2.1 case in test_photoshop_finder_open. |
| Tooling | tools/guest-file-mapping-probe/run_acceptance.py:639,891,1286 | **Changed**. Share guarded Memory navigation and verify setup for the windowless probe. Preserve the stopped-disk receipt. See adjacent test_acceptance and test_receipt. |

### Automatic Finder evidence

The observation workstream enabled [passive selection comparisons](../../SheepShaver/e2e/AGENT-API.md#compare-a-passive-finder-read-with-independent-evidence)
at shared Finder dispatch for qualified, session-owned developer automation.
The observation does not replace the per-workflow witnesses below.

| Route | Policy and reason |
|---|---|
| Functional application, device, installer and network setup through the shared Finder helpers | Automatic when the session, window, VM and diagnostic capability qualify. Unmodified guests need no agent. |
| Desktop, older profiles, unowned input, custom snapshots or missing VM evidence | Skip or report unknown. The reader has no qualified window or memory layout. |
| Measured, treatment and quiet sessions, OpenGL timing, benchmark suite, Quake III, Fractal Carbon and Audion | Disabled to preserve timing and reference independence. |
| Display baseline, paired QuickDraw measurement, acceleration, dispatch and W3 comparison legs | Disabled for matched treatment, seed and control navigation. |
| Input UX, German keyboard layout and native gestures | Disabled to preserve input delivery and latency measurements. |
| Guest API compatibility capture sessions | Disabled to keep the independent reference path unchanged. |
| Finder observation fixture | Automatic sampling disabled. Only an explicit passive trial reads memory, keeping visual-only and Apple event controls separate. |

### Live follow-up after the benchmark display change, 2026-12-29

These runs used private clones and the same rebuilt emulator. They are
functional evidence. The host did not qualify for performance claims.

* On 9.2.2, v02.28, disk-apps-922, isolated multicast passed across Restart
  with the revised 20-second Finder dispatch budget. The first selection
  matched. The next boot lacked fresh VM evidence and returned unknown.
  Neither generation could pass on a memory comparison. Keyboard restart
  passed. The German KCHR test first reported repeated keycode 1c in the
  30 ms burst. An unchanged retry passed. Keep the failed burst in the record.
* The native 9.2.2 ATAPI install on a new 2 GiB target reached Finder but
  exited 226 during shutdown. The product boot now binds its launcher to
  the leased emulator and signals that emulator. A second fresh install
  passed the full lifecycle, including the ISO-free v02.28 target boot
  and shutdown. This covers the native runner, not the packaged installer.
* Finder Copy on disk-bench-clean, VM started, produced 1,855 items in
  each folder but failed display verification when the saved log was
  missing. The runner now archives the lease-checked text used for scoring.
  The repeat passed with SheepStation Display and both catalog counts.
  All nine benchmark configurations explicitly disable the reader.
* The 8.6 layout runner initially failed to connect to the removed RFB
  service. Native ADB input on a private macos86_fresh clone produced
  y then z at the same physical position. The x and composed é controls
  also appeared as fresh folder names on the stopped clone. The observed
  change cannot identify the precise active KCHR. The separate historical
  RFB wire test has no server in this engine and remains unmeasured.

#### Paired Mixed Mode observations

Run `run_mixedmode_live_922.py` with a fresh private directory per boot,
the same probe, native console and disk-apps-922. Use
`--no-finder-shadow` for C and no observation flag for T. All four runs
used the same binary, 9.2.2, v02.28, guest-controlled VM started, and
exclusive boot admission. Each journal and shutdown passed. The interval
runs from the first Finder TestOut window event to the first MixedMode
Done event. It includes setup and guest execution. Reader times exclude
the surrounding focus checks.

| Order | Guest ticks | Automatic observation |
|---|---:|---|
| C | 437 | None |
| T | 551 | Exact name, 180.68 ms |
| T | 667 | Exact name, 487.95 ms |
| C | 506 | None |

Both treatment intervals were longer. Host load and two pairs prevent
attributing the difference or estimating normal overhead. The independent
Finder Copy measurement refused admission before boot.

```text
[LOADGATE] verdict=INVADED phase=during metric=load5 threshold=4 samples=48 min=14.94 mean=17.91 max=20.15 last=20.15 accept_high=0
[LOADGATE] verdict=REFUSED phase=pre metric=load5 threshold=4.0 observed=16.65 samples=11 min=16.65 mean=17.82 max=18.71 waited_s=312 wait_cap_s=300 poll_s=30 accept_high=0
```

### Live evidence on the integration series, 2026-12-28

* Automatic default on private 9.2.2, v02.28 disk-apps-922 clones.
  Unflagged VDE Echo on `a0bf4fa40` matched all four targets across
  Restart (287 to 873 ms for the memory observation). Mixed Mode
  matched the application in 115 ms. Its `--no-finder-shadow` control
  passed without a shadow record. On `b43ca4b56` the host environment
  opt-out suppressed even an explicit `--finder-shadow` and the
  independent Mixed Mode checks passed.
  * The first TCP recovery launch opened OtNetRecoveryProbe but reported
    a mismatch against the typed prefix OtNet. Dispatch now compares
    against the full intended name and keeps the original prefix. Three
    contention runs hit a snapshot or launch deadline, one after an
    exact match and one with automatic observation skipped. Automatic
    sampling now reserves the follow-up snapshot timeout. The recovery
    runner uses one 20 s dispatch instead of 10 s for TCP and multicast,
    inside unchanged peer deadlines. On `fc5f1443c` TCP recovery passed
    independently when the read exceeded two seconds and stayed unknown.
    A second run on the same revision matched the full name in 1,441 ms
    and passed the independent network checks. The multicast repeat on 29 December
    passed with the revised budget.
* [Larger directory trials](FINDER-PASSIVE-INSPECTION-SPIKE.md#larger-directories-and-vm-receipts)
  supersede the earlier 32-child pilot limit. On `9106aa0b5` the isolated
  VDE journey matched four of four selections (4, 35, 33 and 33 entries),
  including AppleTalk after Restart. Echo passed both challenges, with
  replies at TX 33 and 60 of 64. Mixed Mode matched its one selection
  and passed. These comparisons took 466 to 759 ms on VDE and 158 ms
  on Mixed Mode, excluding the surrounding snapshots.
  * In the new 96-child fixture the last, first and middle folders opened
    in VM-on list view (`45f57d9e0`, three matches) and VM-off icon view
    (`9106aa0b5`, two matches and one refused 388-byte read). A fresh
    VM-off clone (`7b1dda178`) matched all six over two cycles. All 12
    active window checks passed. The one unavailable read remains unknown.
    No automatic retry or change to the emulator's memory guards.
  * Independent review exposed stale VM receipts after Restart and a
    focus token that omitted the window class. Both now have regression
    tests. The evidence stays advisory because a later selection change can
    escape the second pass and neither a name nor a window proves mount
    identity.
* [Passive Finder trials](FINDER-PASSIVE-INSPECTION-SPIKE.md) on private
  disk-apps-922 clones (9.2.2, v02.28). The observation workstream added
  opt-in `--finder-shadow` comparisons to `run_mixedmode_live_922.py`
  and `run_net_vde_922.py`. These were the first two pilots. Both now follow the
  [automatic policy](#automatic-finder-evidence).
  Keep the original witnesses. A complete candidate does not prove which
  app will receive the next key.
  * Mixed Mode passed without and with the reader. A preliminary attempt
    exhausted the launch budget during repeated lease checks. The integrated
    reader verifies the whole read under one guarded log operation.
  * Isolated VDE Echo passed across Restart with the reader off and on.
    With it on, System Folder matched. Reads inside System Folder and
    Control Panels (including the post-Restart panel) refused the array
    size. No selection was inferred. The successful restart replies were
    TX 63 and 60 of 64 respectively. Earlier trials timed out closing a
    window and exhausted the TX trace before recording the reply. Those
    runs supply no passing evidence. Keep the existing trace cap.
  * The alternative `--visual-only` control completed six icon states
    without a memory request. The first VM-off list trial refused all
    six reads because the private records occupied a different range.
    The fixed reader uses a separate range only on a logged VM decline.
    On `2b2f8c30c`, six VM-off list and six VM-on icon checks matched
    the fixture names, parent and child IDs and visible highlights. Each
    arm exercised single selection, Shift-click, Select All, clear, a
    different child and reset. The median of these 12 reads was 117 ms
    (73 to 162 ms), excluding the surrounding snapshots. The same code
    took 68 ms for Mixed Mode and 447 to 1160 ms per VDE observation.
    Host load varied. These are sample costs, not throughput estimates.
* Finder Open smoke on the legacy Mac OS 8.6 Internal Edition ISO, ROM v1.1,
  converged in 3.9 s before and 3.7 s after. The nonexistent target failed
  with screen context in 10.0 and 9.9 s. One comparison cannot establish speed.
* SimpleText on disk-apps-922, v02.28, native NVRAM, VM started, agent
  unarmed (152647.34637) saved the expected 35 bytes, quit to Finder and
  shut down cleanly. The stopped disk supplied the content witness.
* [Paired Finder trials](FINDER-SELECTION-SPIKE.md) include VM-on and
  VM-off, a suppressed Open and a disabled-agent control.
* Network fetch on the same 9.2.2 medium reached IE5. The native transport
  rejected the old slash alias. After correction (153109.52516) the expected
  URL was visible, TCP reached the guest fixture port and IE reported a
  connection failure. No nonce GET reached the server. **FAIL**, VM unmeasured.
  Slirp refuses guest access to host loopback by default. Keep this policy.
  One explicitly authorized private boot with loopback enabled
  (160107.50644, VM started) fetched the 145-byte nonce response and shut
  down cleanly. The opt-in also exposes other local services to that guest.
* AppleWorks and Photoshop retries exposed transient utility windows and
  APP vetoes under load. A refused dispatch is a failure, even with a
  correct folder visible afterward. The v02.28 VM-on disk-apps-922
  AppleWorks run (154826.106) replaced 40,960 matches and saved 1,889,987
  bytes before clean shutdown. All 1,294 attempted keys were delivered.
  A repeat with the late-OCR guard (161750.6707) reproduced the result.
  An intervening editor timeout remains a failed attempt. Verify-only
  launch on the installed AppleWorks medium also passed. Installation
  from scratch was first measured in the follow-up below. The coherent VM-on
  Photoshop comparison with native NVRAM on the same medium passed on
  baseline `466bf192e` (13.32 s) and the guarded path (13.24 s, 155858.36972).
  Launch time excludes selection setup. VM-off failed during Desktop
  navigation. Neither comparison establishes a speed or reliability change.
* The 9.2.2 mixed-mode probe (155202.8470) passed both guest negative
  controls and shut down cleanly. The rebuilt default Guest Tools disc
  passed printer-on, printer-off and no-Ghostscript runs. Private clipboard
  and Sound passed, the latter after two earlier refusals (unreadable
  selection and slider pixel mismatch). Command-period cancellation,
  alert capture and two native gesture repetitions with negative controls
  also passed. All used private disk-apps-922 clones on v02.28.
* The PowerBook journey and PowerMac desktop control passed on private
  disk-apps-922 clones (9.2.2, v02.28, VM started). Four distinct battery
  renders, Energy Saver, System Profiler, a new PMU reset followed by
  desktop readiness and clean powerdown were observed. Earlier attempts
  reached a wrong window, missed the menu or signaled the launcher. See
  `test_powerbook_panels` for ownership, reset ordering and signal routing.
* Private VDE on the same medium passed AppleTalk Echo across Restart
  (163848.60414), TCP recovery after replacing the switch and multicast
  leave and rejoin across Restart. Launch verification now requires the
  explicit clipboard isolation argument. Reusing the old console after a
  same-PID reset failed closed. The second challenge uses a new attachment.
  See `test_net_vde_922` and `test_session` for launch and epoch controls.
* Finder at 640x480x32 VM-on passed Standard and Rage 128 in a single
  control and treatment pair. QuickDraw patterned-fill measurement also
  completed one Finder cycle each with acceleration on and off. These
  functional checks under load do not qualify benchmark timings.
* API compatibility used independent private output stores. The two
  QuickDraw arms matched 80/80 fields after restoring the checked-in
  catalogue and normalization files to the store. Two Event Manager
  captures passed the offline repeatability check, as did File and Sound
  Manager. Both GL arms repeated with 71 matches and six explained
  differences. All five admission arms passed. Hardware agreement
  remains unmeasured, so the overall QuickDraw report fails.

### Launch qualification after #294

[Product journeys #309](https://github.com/khawkins98/SheepStation/issues/309)
and [probes and workloads #310](https://github.com/khawkins98/SheepStation/issues/310)
extend the original inventory. A refusal before Open and a timeout after
undelivered Open are different outcomes. The former must leave the input
sink untouched. The latter must reject a stale success witness.

The following records name the revision of the caller or test. Except where indicated, live runs
used the rebuilt `d7321a484` engine, Mac OS 9.2.2, v02.28 and private media.
Native runners used shared-memory console input without Guest Agent requests
or RFB. Some slot templates still print the retired VNC preference. VM-on
means the guest started VM. Hybrid with an explicit declined request means
VM-off. The figures below describe functional runs only.

#### Product and device controls

The [caller tests](../../SheepShaver/e2e/tests/test_finder_launch_refusals.py)
at `7c303f565` inject observations and record input at the Python boundary.
There is no guest, profile or physical transport in these tests. The
[previous live results](#live-evidence-on-the-integration-series-2026-12-28)
remain separate evidence. A row with only an offline control cannot certify
a live pair. See [the later comparisons](#matched-controls-after-315)
for live injection results. Names below omit the `SheepShaver/e2e/run_` prefix.

| Caller | Injected control | Independent outcome or limit |
|---|---|---|
| appleworks_smoke, apps_922, mixedmode_live_922, isa_conformance | Unrelated modal on the AppleWorks folder and application, SimpleText, Sound, MixedMode and ISA. The plain SimpleText path lacks the qualified veto. | Prior editor save, SimpleText file, Sound pixels and MixedMode journal. Both ISA execution passes are recorded below. |
| carbonlib_install, powerbook_battery_check, newworld_922_coexistence | Modal on opening CarbonLib media and installer, Energy Saver, System Profiler or desktop selection. | PowerBook reset and renders are recorded above. The CarbonLib custom panel remains open. See [coexistence](#live-comparisons-after-312) for the Finder portion. |
| siliconsheep_exchange_disk, siliconsheep_shared_folder | Modal at the volume or source before selection or between selection and Open within the qualified scope. | These are the Python routes. The WebView copy below exercises a different caller. |
| siliconsheep_install, siliconsheep_optical, native_atapi_install | Missing volume, optical window, Utilities and Drive Setup through the plain installer wrapper. | Retries expire. This does not exclude a same-title HDD. The earlier native ATAPI lifecycle includes an ISO-free reboot. |
| newworld_persistence, sse2e/hilite | Missing work volume, document or Appearance panel. | Plain UIDump retries expire. A changed highlight after reboot requires separate colour evidence. |
| net_fetch_922, net_vde_922, net_vde_recovery_922, sheepssl_922, vde_guest_ui, printer_922 | IE5 parent replaced, unrelated modal on AppleTalk, OtNet, Navigator, VDE and Setup. | Prior nonce, private-switch recovery and print receipts are distinct. No new loopback exception. No claim for a fresh SheepSSL fetch. |
| input_ux_922, native_gestures_922, guest_layout_fidelity | Modal before InputUx, BgDialog and GuestGesture. Layout retains stopped-disk filename controls. | Physical key output, gesture and 8.6 layout evidence remain in the original runs. |

#### Paired launch and result checks

* At `9e4077b89`, `run_isa_conformance.py` on
  `newworld-native-product-v0228`, VM-on, the productivity 9.2.2 disk
  and a fresh TestOut volume passed six capsules in both the JIT and
  interpreter-range journals. `run_newworld_persistence.py` used its
  separate `newworld-e2e` baseline, 9.2.1, ROM v02.27, hybrid policy
  with VM off in both architecture receipts, iso-921 and a private
  combined ATA disk. SimpleText reopened NSPersist381 after authentic
  shutdown and the guest edit survived the same-artifact reboot.

* Packaged WebView `openFromFinder` at `8b1475b29` uses SDL3 in the imported
  desktop profile, VM-on, with Software Update disabled on a private
  macos922-import-source clone. The [helper](../../SheepStation/test/webview/guest-ui-snapshot.ts)
  copies the actual observations, substitutes SimpleText through the
  Process Manager validator, repeats the nonce or replaces the WindowPtr.
  Each comparison must report its exact reason and zero input before the
  real Open. This exercises the actual validator with a counting sink.
  It does not force the live guest into another app. Exchange recorded
  all three refusals, then duplicated the seed. Both stopped root data
  forks matched all 167,936 bytes. Optical also recorded zero inputs on
  each control, identified the mounted volume and restored the desktop on
  guest eject with an emulator acknowledgement. For the other two apps see
  [the installed UnClassic comparison](#live-comparisons-after-312).
* `run_audion_workload.py` at `a4612971c` and
  `run_fractal_carbon_workload.py` at `8b1475b29` used
  `newworld-e2e-v0228`, disk-apps-922 and VM-on. The original Audion
  launch timed out looking for Audion while the process was Audion 3.
  The exact name passed encode, quit, relaunch and separate AIFF and MP3
  playback checks. The 480,697-byte stopped MP3 decoded to 1,323,598
  nonzero frames. Fractal Carbon confirmed the render title, canvas,
  About dialog and shutdown. Offline controls at `7fab1ec1f` suppress
  Audion Open and remove the Fractal owner before render.


* `run_appleworks_install.py` at `b76d59de8`, `newworld-e2e-v0228`, VM-on.
  The reusable setup disk already contained AppleWorks. Start from an
  uninstalled **writable private clone** of disk-bench-clean, set
  `NS_E2E_APPLEWORKS_DISK` to that clone and
  `NS_E2E_APPLEWORKS_INSTALLER_DIR` to a directory containing only the
  installer application with both forks. The driver shares it read-only.
  The original Quit left a Restart alert and shutdown failed. The revised
  run saw Install on the named destination, success, a live Restart
  button, CUDA reset, rebind, new READY and clean exit. A second boot
  with `NS_E2E_APPLEWORKS_VERIFY=1` and the share disabled reached
  AppleWorks 6 Starting Points and shut down cleanly. On a separate clean
  clone, requesting Missing Target refused Install with INCONCLUSIVE.
  The stopped catalogs contained AppleWorks 6.app only on the positive
  disk. The
  [offline controls](../../SheepShaver/e2e/tests/test_appleworks_install.py)
  reject a desktop-only target match, changed pointer or owner, hidden
  button, Uninstall and a previous generation's reset.
* `run_photoshop_smoke.py` at `d7321a484`, `newworld-e2e-v0228`,
  photoshop701-clean-benchmark-v2, VM-off. In run 090039.17687 Photoshop
  reached its first modal and exited cleanly. In 090934.81556 a test
  wrapper sent Cmd-W to displace the Adobe Photoshop 7 parent immediately
  before `_prepare_photoshop_open`. The actionable Finder check refused
  before profiling or app Open. One unexpected pass does not retire #1898.
  [Timed journey tests](../../SheepShaver/e2e/tests/test_newworld_workload.py)
  at `615781919` and `53ada05b7` inject a matching APP during selection. Dropped Open fails
  and a fresh event passes without shifting the start of typing.
* [Game census controls](../../SheepShaver/tools/tests/test_rage128ps_census_guest_exit.py)
  at `e867da48f` demonstrate why the last window check alone was insufficient.
  A matching log event during typing could accompany an already visible
  window. The cursor now precedes the chord, after selection. Folder entry
  additionally requires the resulting WindowPtr. The namesake optical
  window, displaced parent, interrupted modifier, viewport retry and
  relaunch tests run without media. Neither required game disc was present.
  [Metal delegation](../../SheepShaver/e2e/tests/test_run_rage128ps_metal_ab.py)
  reaches the actual census executable and reports incomplete before staging
  because joined native frame receipts are unavailable.
* [API probe tests](../../SheepShaver/e2e/tests/test_probe_launch.py) exercise
  all six API drivers and the guest-testbench guard. Unrelated dialogs
  receive no dismissal. A matching title during typing or a nonempty result
  directory cannot substitute for a new journal. Five rebuilt probe families
  restored all ten checks skipped on a clean checkout. Anchor B was rebuilt
  separately. A stopped file is still required after the live window check.

#### Graphics and API receipts

These runs used `newworld-native-product-v0228`, VM-on, the Quake III
installed system fixture and a fresh TestOut disk. Hosted runs used a
private derivative prepared by Install Hosted OpenGL. The setup alert
contains ParamText substitutions. The first strict text-only read refused
it. At `309053ceb` the runner matched the live fields and visible message,
rechecked owner, pointer and default OK after capture, and verified the
stopped library forks. No selection queries run inside the scored interval.

| Caller | Control | Live result |
|---|---|---|
| run_qd_pattern_measure_922 via run_display_baseline, `9e13112ca` | [Stale Ready, missed go or quit](../../SheepShaver/e2e/tests/test_graphics_probe_controls.py). The shared helper also serves QD acceleration and W3. | Drawing passed with acceleration off, on and fallback hook, including guest journal and shutdown. This does not exercise each full suite. |
| run_display_mode_matrix and run_qd_dispatch_probe, `9e13112ca` | [Short-lived launch controls](../../SheepShaver/e2e/tests/test_display_mode_dispatch.py) with and without a post-dispatch event. | The [live comparisons](#live-comparisons-after-312) also drop both Opens. A Finder return alone cannot establish execution. |
| run_host_opengl_pixel, `9e13112ca` | Reject stale or missing selector 408, even on a zero-swap path. | Standard Display front-buffer finish and flush passed. Supplying the ABI probe in place of the textured binary was a setup error and failed for missing swaps. The intended textured probe passed six swaps, zero rejects and the stopped pixel journal. |
| tools/guest-testbench/run_opengl_correctness_922, `733ff98ee` | Injected modal on both launch modes. Apple reference forbids bridge activity for the whole boot. | Apple indexed passed, including stopped output and shutdown. Hosted indexed at `1956439c5` passed 19 swaps and zero rejects with CVA on. |
| tools/api-compat/run_eventmgr_live_922, `733ff98ee` | Unrelated modal and typing-time title. | Both captures passed the repeatability check. |
| tools/api-compat/run_filemgr_live_922, `733ff98ee` | Modal and stale event at the same Open boundary. | Both dual-fork captures passed repeatability. |
| tools/api-compat/run_sound_live_922, `deb9e4025` | Modal and stale title at dispatch. | Two channel and callback journals passed repeatability. |
| tools/api-compat/run_gl_live_922, `deb9e4025` | Unrelated modal, pre-Open summary and fallback bridge veto. | Both Apple and hosted routes repeated twice. Guest comparison passed. Hardware remains unmeasured under #290. |

### Live comparisons after #312

These functional checks used fresh private media, Mac OS 9.2.2, ROM v02.28,
and native shared-memory input unless specified. The guest started VM except
on the Pinball fixture and the installer boot. Host load exceeded the quiet threshold. No timings
qualify. The tests used no Guest Agent replies or host loopback exemption.
The caller revision is `76ffd2a69` except where noted. Injected drops
suppressed the final Command-O at the input boundary, leaving folder
navigation, launch deadlines and outcome checks in place.

| Caller and medium | Control | Independent outcome |
|---|---|---|
| `run_apps_922.py`, productivity disk, `newworld-e2e-v0228` | Withholding application Open separately for SimpleText and Sound produced launch failures. An earlier SimpleText attempt stopped at the Applications parent before injection. | The stopped NSSTSmoke file contained the typed line in 35 bytes. Sound recorded 9,972 non-silent frames and a peak of 5,394. One earlier Sound run refused the slider because the framebuffer differed. |
| `run_newworld_922_coexistence.py`, `2728329ec`, imported system, two private work disks, ExtFS and iso-922, `newworld-native-product-v0228` | In the empty-start Finder portion, suppressing Open and its retry expired for WorkDisk1 and Mac OS 9.2.2. The harness then restored input for each target. | Both exact windows appeared. Special > Eject removed the CD, four volumes remained and reinsertion restored five with optical generation 1 to 3. Clean powerdown. The separate host mount and coherence step was excluded from this investigation. No full Gate A claim. |
| `run_qd_dispatch_probe.py`, control_standard, Quake III system and TestOut, `newworld-native-product-v0228` | DisplayNodeProbe ran. Withholding both NqdDispatchProbe Opens failed its foreground wait. | Both stopped journals passed. RGB24 and raw32 each reported `0x73710cf86ad7dd16`. |
| `run_display_mode_matrix.py`, same profile and system after private ATI-disable preparation | Both standard_control_vm_on and core_vm_on refused the missing ModeQualProbe after two suppressed Opens per leg. | The two normal boots passed. The core journal recorded 12 steps, 20 verified hits and zero errors. |
| `run_newworld_workload.py pinball-smoke --shared-slot`, bench ATA drv526 plus e2e-apps, `newworld-e2e-v0228`, guest-controlled VM did not start | Dropping Open after typing 3D Pinball Demo timed out before profiling. | Ultra Pinball appeared, activity and Quit passed. The JIT fast path was off. No benchmark comparison. |
| `ss-rage128ps-game-census.py`, `newworld-ati-rage128ps-spike-v0228`, macos922-games-installed with stock NDRV | Closing E2E Games during selection refused Desktop. In a separate boot, replacing the installed folder during typing produced matching Finder events. Nine fresh observations showed Sacrifice at `0x006a7990` instead of `0x006a7a40`. Both controls sent zero game Opens. | Normal folder Open reached the 16-item installed folder. An empty 16 MiB HFS image wrapped as read-only optical media supplied the second window. The captured CD icon and zero-item listing distinguished it from both the installed folder and an 80-item namesake partition. Guest powerdown passed. This exercises the census guard only. Retail launch and Metal frame comparison remain open. |

The Python controls were injected locally in the guest process drivers.
For the matrix runners the interception must run inside the single-boot
or single-leg Python process. Wrapping only the parent produced normal
passes with zero injections. Those runs do not count as negative controls.

Packaged WebView used SDL3 with VNC disabled. After separate create
and install stages on an isolated library, `run_golden_path.py --stage
unclassic` passed at `3109a6461` with a freshly seeded apps disk. The Mac used the direct Rust launcher, iso-922 and a new private
system disk with the published 0.2.6 kit. VM started on the installed desktop.
The installer retains the initial choice. The installed Mac toggled UnClassic
off and on with the same token. The test checked both live ATA paths and
the supervisor socket. The fresh volume needed File > Update Shortcuts.
Typing Firefox before this had reopened Software Center.

For each guarded Open, the WebView helper rejected a wrong owner,
stale nonce and replaced parent on copies of live observations, with
zero input calls to the counting sink. The normal route opened UnClassic
from Desktop and launched Software Center and Firefox from that volume.
Guest-only captures showed the seven-entry catalog and Firefox New Tab
with the address bar. Checks sample below the catalog loading line and
above the centered launcher splash. Both applications quit back to Finder.
The guest acknowledged powerdown and the supervisor socket disappeared.
No external site or loopback access was required.

### Matched controls after #315

The [#309](https://github.com/khawkins98/SheepStation/issues/309)
and [#310](https://github.com/khawkins98/SheepStation/issues/310)
comparisons below used the merged `3d19acc72` callers and emulator
SHA-256 prefix `76c0bb8ed7dd`. The two browser experiments stopped
before transfer scoring and reported VM unmeasured in their summaries.
The owned boot logs independently confirmed that VM started.

| Coverage | Outcome |
|---|---|
| [Browsers and devices](#browser-and-device-launches), [private network](#private-network) | Both browsers reached launch only. Printer, PowerBook, AppleTalk and TCP recovery passed normally and rejected dropped input. |
| [Probes](#application-probes), [input](#input-and-gestures) | Mixed Mode, ISA pass A, gestures, alert capture and Command-period cancellation have matched controls. |
| [SimpleText](#simpletext-persistence), [Appearance](#appearance-and-native-nvram) | Edits and highlight values persisted. Missing Opens stopped both callers. |
| [Workloads](#workload-launches) | Fractal Carbon and Audion passed. Quake III failed even with normal input. See [the later hosted and stock comparison](FINDER-ROUNDUP.md#quake-iii-launch-checks). |

Temporary Python wrappers intercepted the indicated input. A negative counts only
when the interception ran and the production wait refused the missing
outcome. An earlier failure to acquire a slot, qualify the parent or
reach Finder does not count. A successful wait still needs an independent
outcome. No quiet-host timing or physical-hardware comparison is claimed.

#### Browser and device launches

These runs used `newworld-native-product-v0228`, Mac OS 9.2.2, ROM
v02.28, native shared-memory input, VNC disabled and private
`disk-apps-922` clones. No Guest Agent or host loopback exemption.
For the browser and printer comparisons the wrapper withheld the final
Command-O, let the original wait expire, restored input and repeated
the launch on the same guest.

* `run_net_fetch_922.launch_ie5`, guest-controlled VM started. With
  Internet Explorer 5 frontmost in Finder, suppressing the helper's
  `chord` call exhausted the 60-second event wait. Restoring it gave a
  fresh Internet Explorer event, a qualified document and a visible
  about:blank window. The wrapper stopped at `type_url` before sending
  any URL. The enclosing fetch result was FAIL. This measures the
  browser launch only, independently of the earlier network transfer.
* `run_printer_922 --mode on`, guest-controlled VM started. Rebuilt
  the Guest Tools launcher and disc without a CA. Suppressing
  `finder._send_key` for the Setup dispatch in SheepStation Printer
  exhausted the 45-second Print Test Page wait. Repeating the dispatch
  from the same parent reached the live button and sent confirmation.
  The normal verifier accepted one 10,118-byte Letter PDF with the test
  token and heading. Guest powerdown passed. Printer-off and missing
  Ghostscript are separate earlier output checks.
* `run_sheepssl_922._launch_browser` with Navigator, guest-controlled
  VM started. A first slot conflict prevented boot. On retry the wrapper
  called the Navigator branch inside the net-fetch fixture, suppressed
  the Netscape Communicator dispatch and observed the 60-second event
  timeout. Repeating navigation and dispatch produced a new Netscape APP
  event and the New Profile Setup window. The wrapper stopped there,
  leaving net-fetch at FAIL. No profile creation, trust changes, SSL
  transaction or website visit was tested. The IE5 branch delegates to
  the IE helper above.
* `run_powerbook_battery_check --mode laptop`, guest-controlled VM
  started on both clones. Withholding Energy Saver and Apple System
  Profiler Opens separately exhausted the 25- and 45-second waits.
  After restoring input, Energy Saver passed but Profiler's window
  appeared without a fresh snapshot after its hardware scan. That run
  failed. A fresh normal boot passed both ownership checks after capture,
  four distinct battery renders, a same-process PMU reset, a second
  settled Desktop and authentic powerdown.

#### Private network

The private VDE comparisons used separate `disk-apps-922` clones and
switches for normal and dropped input. Mac OS 9.2.2, ROM v02.28,
`newworld-native-product-v0228`, guest-controlled VM started, native
shared memory, no Guest Agent. The local wrapper added
`--vncserver false` to the launch arguments and to the exact expected argument list
where checked. It intercepted `finder._send_key` for the named dispatch
in the negative boot only. No peer deadline was extended.

* `run_net_vde_922.panel_open`. Withholding AppleTalk Open left Control
  Panels in front. The panel wait expired after 30 seconds. On the normal
  boot the driver authenticated the panel and Connect via control.
  Both distinct Echo challenges passed with GMAC evidence across an
  authentic guest reset. The second generation attached a new console.
  The guest powered down cleanly.
* `run_net_vde_recovery_922 --mode tcp-recovery`. Withholding
  OtNetRecoveryProbe Open in TestOut left a DHCP exchange but zero TCP
  echoes. The pre-loss peer timed out with exit 4. The launch helper
  itself did not reject the dispatch. The normal arm passed with two
  echoes before and two after private switch replacement, a matching
  guest journal and clean powerdown. This does not qualify the separate
  multicast restart path.

#### Application probes

Both probe binaries were rebuilt from source with the pinned Retro68
toolchain. The comparison used Mac OS 9.2.2, v02.28,
`newworld-native-product-v0228`, native shared memory, VNC disabled
and no Guest Agent. Inside `finder.open_app` suppress only the application
dispatch by matching `expected_name` in `_dispatch`. Preserve Opens for
TestOut. After the launch timeout restore input and repeat `open_app`
with its original arguments.

* `run_mixedmode_live_922`, Quake III installed system, private TestOut,
  VM started. The negative timed out waiting for MixedModeLiveProbe.
  Passive inspection reported `unrecognized-layout` on both attempts.
  The stopped journal passed validation. Both guest negative controls
  and all six host mutations were detected. Clean powerdown. No selection
  identity was inferred from the unavailable memory observation.
* `run_isa_conformance --single-pass --native-nvram off`, JIT pass A,
  `disk-apps-922`, TestOut, VM started. After the suppressed Open the
  IsaConformancePef wait expired after 57 attempts, with the final
  snapshot unavailable. Restoring Open passed all six journal capsules
  with zero failures or interruptions and a nonce-bound testbench exit.
  The interpreter-range comparison remains the separate earlier run.

#### Input and gestures

On 29 December 2026 each arm used a fresh private `disk-apps-922` clone and a
new TestOut disk at `3d19acc72` (engine SHA-256 prefix `76c0bb8ed7dde0`).
Mac OS 9.2.2, ROM v02.28, `newworld-native-product-v0228`, guest-controlled
VM started. Each run used the native shared-memory console and RPC input,
with VNC disabled, SheepSSL off, no Guest Agent and no Finder memory sampling.

A local wrapper intercepted `sse2e.finder._send_key` only for `super-o` from
`dispatch_open` on the named TestOut child. It logged the attempt and returned
without sending that chord in the negative arm. Opening TestOut, typing the
prefix, checking focus and waiting for the application ran unchanged. The
negative verdict is a runner **FAIL** after dispatch. The separate
[modal tests](../../SheepShaver/e2e/tests/test_finder_launch_refusals.py)
exercise refusal before dispatch.

| Caller and prefix | Dropped Open | Normal input |
|---|---|---|
| [Native gestures](../../SheepShaver/e2e/run_native_gestures_922.py), `GuestGesture` | No Gesture Probe window within 30 s. | Guest journal matched all five corners twice idle and twice loaded. Distorted stroke rejected with `--with-negative-controls`. |
| [Input UX](../../SheepShaver/e2e/run_input_ux_922.py), `--mode alert-capture`, first `BgDialog` | Finder remained at TestOut. The 30 s wait for the BgDialogProbe dialog failed. | Both guest journals passed. Three alerts dismissed with zero stray mouse-downs. No clicks reached the background dialog or its window. |
| Input UX, `--mode cmd-period-cancel`, `InputUx` | Finder remained at TestOut. The 30 s wait for InputUxProbe's CmdPeriodProbe window failed. | Wrong target sent zero keys. The journal showed cancellation at 47 ticks, modifier release and clean input after a 300-tick nonpolling spin. |

All three normal runs powered down with clean DSErr checks. The dropped
runs ended at missing launch and provide no shutdown result. The launch
pairs (drop then normal) were `112707.33989 / 112939.45595`,
`113151.57981 / 113407.68491` and `113701.81623 / 113845.91637` in table
order. These comparisons cover the named prefixes and modes only. The later
alert reactivation, keyboard restart and timing modes have no separate
dropped-Open result here.

#### SimpleText persistence

Both storage journeys used native shared-memory input, VNC disabled and no Guest Agent.

`SheepShaver/e2e/run_newworld_persistence.py` used `newworld-e2e`,
Mac OS 9.2.1, ROM v02.27, hybrid policy and VM off. Each run combined
a locked `iso-921` boot partition with a fresh writable `NSPersistData`
partition. In the normal run, SimpleText opened `NSPersist381`, saved
an edit, and reopened it after authentic shutdown and reboot of that
same disk. The stopped HFS file kept CNID 16 and identical edited bytes
(SHA-256 prefix `bdfc2f42071d`) across both shutdowns. The source ISO was
unchanged.

Two fresh create runs wrapped `uidump.finder_open_and_wait` with a
console proxy that dropped only `super-o` for the named target and
forwarded all other input. Both returned exit 3 before editing.

* Suppressing all three Opens for `NSPersistData` left only Desktop.
* Suppressing all three Opens for `NSPersist381` left the volume and Desktop.

Both timed out with `OPEN-UNMEASURED` because plain UIDump had no
qualified keyboard owner. The helper's `Open sent=True` reflects the
attempt at the proxy boundary. It cannot prove delivery. These controls
demonstrate failure on a missing window, without ruling out a pre-existing
window of the same name.

#### Appearance and native NVRAM

`SheepShaver/e2e/run_hilite_persistence.py` via `sse2e/hilite.py` used
`newworld-native-product-v0228`, Mac OS 9.2.2, ROM v02.28 and a private
`macos922-import-source.dsk` clone. Guest-controlled VM started. The
packaged app supplied `--nvram-exec` with a fresh private NVRAM bundle.

The normal run opened Appearance through System Folder and Control Panels.
Azul, Purple and Green produced distinct highlight values. Green
(`ccccffff6666`, initially `ccccccccffff`) survived both a same-process
guest Restart and a full powerdown and relaunch. Both legs reported
`PERSISTED` with native store evidence. All seven UI readings had
`DSErrCode=0000`.

On a separate fresh clone, the same proxy let Finder open the boot
volume, System Folder and Control Panels, then suppressed all seven
Open requests for Appearance during the 120-second caller budget.
The runner stopped before colour selection with exit 3 and
`OPEN-UNMEASURED` (deadline exhausted without a final snapshot).
Restart and relaunch were unmeasured on this arm. This tests dropped
input on the standalone caller, not the separate wire-off control.

#### Workload launches

On 2026-12-29 the runners at `3d19acc72` used Mac OS 9.2.2, ROM
v02.28, native shared-memory input and fresh private disks. The emulator
SHA-256 started with `76c0bb8ed7dd`. Shared admission and a busy host limit
these results to functional evidence. No timing or hardware comparison.

For the negative arm, a temporary Python wrapper intercepted
[`finder._send_key`](../../SheepShaver/e2e/sse2e/finder.py) only for
`super-o` directly inside `_dispatch` with the target application's
`expected_name`. It logged the drop and returned without delivering the
key. Folder navigation, typing, deadlines and outcome checks ran unchanged.
Both arms disabled Finder sampling and used no Guest Agent.
The runners selected `NS_E2E_CONSOLE_TRANSPORT=shm`. The slot template
still printed `[WINDOW] intent ... vncserver=1`. The engine
[ignores that retired preference](https://github.com/khawkins98/SheepStation/blob/3d19acc72/SheepShaver/src/prefs_items.cpp#L66).
No RFB service or client participated.

##### Render and audio

Both runners used `--shared-slot`, `newworld-e2e-v0228`, `disk-apps-922`
and guest-controlled VM. The VM shadow log confirmed VM started.
Each boot recorded an owned `[CONSOLE-FRAME] source=sdl3-ati` snapshot.

* [Fractal Carbon](../../SheepShaver/e2e/run_fractal_carbon_workload.py)
  used the staged FractalCarbon disc. The first negative attempt
  (`112702.33262`) timed out closing Finder window 3 before injection.
  Normal run `112916.44047` observed the completed render title, 632 by
  398 canvas (SHA-256 prefix `bcbc5cad5ee3`), About dialog and clean exit.
  In `113801.86443` the wrapper dropped Open for AltiVec Fractal Carbon.
  The launch wait expired with the FractalCarbon volume still in front.
* [Audion](../../SheepShaver/e2e/run_audion_workload.py) used the
  Audion302 disc and `--verify-playback`. Dropping the initial Audion 3
  Open (`113046.52009`) timed out at launch. Finder still showed the
  Audion 3.0.2 folder. Run `113316.62781` encoded, quit, relaunched and
  passed both AIFF and MP3 playback checks. With the host mount fallback
  disabled, offline HFS+ inspection of the stopped clone yielded one
  480,697-byte MP3 that decoded to 1,323,598 nonzero frames.

##### Quake III demo remains open

[run_quake3_demo.py](../../SheepShaver/e2e/run_quake3_demo.py) used
`quake3-installed.dsk`, `newworld-ati-cursor-v0228`, Rage 128, VM started
and explicit `--console-transport shm` on both boots.

* Normal run `113951.275` failed the foreground wait. The APP log named
  MacQuake3 with a zero window pointer at tick 3794 and Finder at 3796.
  The final UI request timed out awaiting its nonce. The failure capture
  was entirely black (640 by 480, all RGB channel maxima zero). This
  transient event and frame cannot establish launch or a playable scene.
  The runner never reached the [marked console score](https://github.com/khawkins98/SheepStation/blob/3d19acc72/SheepShaver/e2e/run_quake3_demo.py#L204)
  or the Rage 128 primitive checks. The cause remains undetermined.
* Run `114211.8208` dropped Open for MacQuake3 and timed out at the same
  wait. No MacQuake3 APP entry appeared. The active Finder window still
  showed Quake 3 Demo. This confirms refusal only. Hosted OpenGL uses a
  separate launch path and was outside this comparison.

#### Additional launch controls at `f6d99627c`

The [matched comparisons](FINDER-LAUNCH-CONTROLS.md) cover multicast
and keyboard launches on both sides of Restart, alert capture, cursor launch, the
8.6 Keyboard panel, Python shared folders and imported ATA, native
installer navigation with both UIDump modes, and the iMovie and
CINEBENCH suite setup. The iMovie failure exposed a missing log after
forced termination. The repeat retained the leased log and failed
at the same wait. None of these runs qualifies performance.

#### Final launch comparisons and exceptions

The [roundup](FINDER-ROUNDUP.md) records the remaining #309 and #310
comparisons. Earlier entries describe their individual revisions.
Use the following boundaries when interpreting the results.

* **Packaged workflows.** Generated HFS+ volume Open and imported ATA
  document Open have separate evidence. Native HFS+ host transfers
  require a mount and were excluded. The optical comparison used the
  console owner. The combined installer used a private preformatted
  target. Separate CLI attachment and blank-target preflight failures
  occur before Finder. The launcher checks stop before license and copy.
* **Legacy callers.** The 8.6 VDE guest produced real network traffic
  across switch replacement. CarbonLib reached the license. Its second
  installer launch has offline modal and panel checks only. The existing
  extension was verified separately on a stopped copy. No new CarbonLib
  installation is claimed.
* **Graphics.** The census and Metal delegation checks cover dispatch
  and refusal before staging. Joined native frame receipts and retail
  game execution remain outside that result. W3's post-Restart launch
  now uses a fresh console. Its pixel mismatch remains a graphics failure.
* **Workloads.** The hosted Quake III demo passed. The stock path showed
  startup activity but failed its foreground wait and produced a black
  frame. Suite setup and dropped input checks do not certify benchmark
  numbers. Keep reference and timing intervals free of selection probes.

### Inspection and supporting interfaces

* [The inspector](../../SheepShaver/e2e/sse2e/inspect_ui.py) exposes a shared record, readable output, JSON and native overlays. `inspect_ui` covers refused attachments, absent state and frame binding. [Agent examples](../../SheepShaver/e2e/AGENT-API.md) describe the separate cooperative read.
* The Python and Rust RPC clients expose the diagnostic selection read. `guest_agent_rpc`, `SheepShaver/src/guest_agent_bridge_test.cpp` and `SheepShaver/tools/tests/test_gate_verdict_boundaries.py` cover wire and trust limits. No MCP authority is added.
* [The diagnostic probe](../../SheepShaver/tools/diagnostics/finder-observation.py) exercises paired observations, ambiguous input and a deliberately suppressed Open. Its timing and test keystrokes are experimental controls. Its presence does not establish recipient reliability.
* `sse2e/driver.py`, `menus.py` and `file_dialog.py` retain their existing semantic controls. See `menus` and `file_dialog` tests. This Open audit does not certify every coordinate or readiness wait in ad hoc scripts, CI wrappers or dialog journeys.

### Other runner dispositions

These rows are exceptions to Finder Open migration. Each retains its own
control or delegates responsibility at the specified boundary.

| Workstream | Runner | Source evidence and reason |
|---|---|---|
| Lifecycle | ati_video, audio_922, newworld | Finder readiness and frame or audio observations, then shutdown. audio_922:184 invokes newworld. No item launch. |
| Lifecycle | disk_repair, installed_target_check, siliconsheep_import | Repair confirmation, post-READY health and import/restart verification. installed_target_check:664 is an observation interval. Injected observers such as nvram have separate rows. |
| Lifecycle | pram_roundtrip, smoke, uidump_smoke | scenario.run_lifecycle or boot snapshot. Keep shutdown and persistence witnesses. |
| Storage | extfs_restore, work_disk_restore, newclassic_volumes, writable_volumes, volume_rust_client, hle_disk | Snapshot, file/volume RPC or disk driver probes. Inspect guest I/O, volume enumeration and restore receipts. Importing runner helpers does not execute their launches. |
| Input | input_at_failure, pointer_transport, layout_fidelity, modifier_fidelity | Delivery itself is measured. Preserve pointer sweep and Cmd-N modifier test. The removed RFB server prevents the separate KeyY/keysym wire test. modifier_fidelity:69 checks Finder menu ownership. |
| Reference | qemu_922_visual_route, qemu_memory_persistence, qemu_q1a_feasibility | Independent QEMU visual and injected navigator routes. Retain operator frame acceptance and persistence witnesses. No SheepStation RPC. |
| Shared | phase_attempt | Executes supplied command through phase_attempt.run_phase. Evaluate the child workflow, preserve attempt receipts. |
| Shared | newworld_restart | _finder_restart checks the enabled Special menu and geometry before guest input. Keep same-PID restart witness. |
| Workloads | benchmark, uidump_live_speedometer, uidump_live_shutdown | Speedometer starts automatically or the system presents shutdown. Keep modal controls and independent pixel tests. scenario.run_benchmark is separate from scenario.run_workload. |

### Regression check and limits

Run `python3 -m pytest tests/test_finder_open_inventory.py` from
`SheepShaver/e2e` with the harness environment. At the reviewed revision the guard lists 18 literals across 17 entries, including one evidence field. It also checks the three remaining calls to the low-level helper, including both internal UIDump calls with conditional or required context checks. The inventory test compares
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
