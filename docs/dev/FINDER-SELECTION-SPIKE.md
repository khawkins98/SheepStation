# Finder selection via local Apple events

**Current use.** The inspector's `--selection` option asks an experimental
Guest Agent to contact Finder. It remains opt-in because asking Finder can
disturb the UI being observed. Eligible developer automation instead
[reads Finder memory](../../SheepShaver/e2e/AGENT-API.md#compare-a-passive-finder-read-with-independent-evidence) by default
during guarded Opens, without contacting the agent.

On 28 December 2026, a spike based on `a687fb497` read Finder selection over
the existing [guest agent](GUEST-AGENT-DESIGN.md). No AppleTalk setup was needed.
This is cooperative information for exploration. Never use it alone for a gate
verdict or as proof of focus, rendering, or input delivery.

## Qualification checkpoint for [#289](https://github.com/khawkins98/SheepStation/issues/289)

Keep the query opt-in and diagnostic. A caller cannot infer an empty selection
from error -50, identify the contents of a newly opened folder from a selected
container, or infer input delivery from a cooperative response. No product
journey polls selection. Listing directory contents would expand access to
guest filenames without resolving focus or which view received the input.
Omit the MacBinary argument to run without Agent software on the fixture.
On disk-apps-922, v02.28 (154505.95510), the native overlay and JSON showed
Finder, the AppleWorks 6 folder, enabled Open and disabled Duplicate.
Selection returned agent-absent, unavailable and no items array. The same
session opened Zprobe and powered down with exit 0.

The default Retro68 build matched the release manifest's agent fork hashes.
The opt-in build differed, as required for a separate diagnostic disc.

Run from SheepShaver after the opt-in build below. Use a private clone per
run (the diagnostic clones its input). Repeat with --vm-off in place of
--list-view for the icon arm, or --disabled for the unarmed control.

```sh
PYTHONPATH=e2e:tools/core tools/ns-boot-lock.sh shared --purpose finder-observation -- \
  e2e/.venv/bin/python tools/diagnostics/finder-observation.py \
  "$(tools/sheep resolve disk-apps-922)" build/qualification/agent/SheepStationAgent.bin \
  --pairs 2 --list-view
```

On 2026-12-28 with newworld-native-product-v0228, Mac OS 9.2.2,
disk-apps-922, native console and no VNC, the guest reported VM started
(list, run 152559.33269) and declined (icon, 152906.38565). Both shut down
with exit 0. Keep observations.jsonl, frames, snapshots and shutdown.json
private. The baseline spike and original acceptance plan follow this update.

| Context | List VM-on query / control ms | Icon VM-off query / control ms |
|---|---|---|
| Finder | 388 / 392, 240 / 397 | 423 / 425, 772 / 429 |
| SimpleText | 507 / 508, 419 / 511 | 622 / 629, 478 / 627 |
| Save dialog | 871 / 878, 483 / 875 | 737 / 747, 521 / 741 |

The first pair queried first. The second delayed first using the preceding
latency. These are elapsed intervals, with unequal exposure and only two
pairs per context. In list view the highlight moved from Beta to Alpha and
SimpleText rendered x in all four trials. In both arms the focused Save
field (item 10) changed from b to z in every trial. Finder appeared in the
SimpleText APP trace in both conditions (list query counts 1, 1 and control
counts 2, 0). Neither a causal focus change nor its absence is established.

The shortened prefix Alp still selected Alpha. Four simultaneous selections
and identically named Twin items with different parent IDs (17 and 21)
were distinguishable. Opening the containers could leave the parent
selection visible. After closing windows the desktop could report Zprobe.
Clicking blank desktop in the icon run gave guest error -50. Suppressing
Open despite a matching selection timed out with Zprobe still frontmost.
The subsequent real Open succeeded. In the unarmed VM-on trial (152008.12413)
the query was unavailable and the native overlay and Finder journey still
worked. Legacy refusal and malformed replies have synthetic coverage.

## Reproduce

Build the emulator with the bridge changes. In a separate Retro68 build of
`SheepShaver/tools/guest-tools-launcher`, add `-DNS_FINDER_SELECTION_SPIKE=ON`
to the CMake configure command from [host-tools.mk](../../SheepShaver/mk/host-tools.mk)
and build target `SheepStationAgent_APPL`. Use the resulting MacBinary on a private
test disc, outside release packaging. Launch the agent in an armed, nonce-bound
guest. Use the owning Python session's existing RPC client.

```python
import secrets
reply = rpc.guest_agent_request("get_finder_selection", nonce=secrets.token_hex(8))
if reply.ok and reply.result is not None and not reply.result["truncated"]:
    print(reply.result["selection"])
else:
    print("Selection unknown", reply.outcome, reply.os_err)
```

Verb 5 takes no arguments. One noninteractive Finder get-data request asks for
selection as an alias list. The agent converts entries to FSSpecs, bounded by
32 entries and the 2048-byte reply. Each record after the shared GARP header
contains signed big-endian vRefNum (16 bits), parID (32 bits) and a Pascal
MacRoman name. Compare all three within a mount. Parent IDs identify directories,
not window instances. There is no new MCP tool.

## Live observations

Mac OS 9.2.2, v02.28, guest-controlled VM started, private clone of
`disk-apps-922`, profile `newworld-native-product-v0228`, native console,
read-only Zprobe fixture. Successful slot run `20261228-141624.41490` ended
with acknowledged powerdown and exit 0. Earlier fixture attempts included
an unreadable raw disc (replaced with the Guest Tools APM layout) and an
idle interactive session that timed out before probing.

- Selecting Alpha returned Alpha. Clicking Alpine returned Alpine. Select All
  returned Alpha, Alpine, Beta and ProbeAgent. The Twin folders inside Alpha
  and Beta returned the same name and volume (-2) but parent IDs 17 and 21.
- Immediately after opening Alpha or Beta the reply still named that folder
  in the root. The front window contained no highlighted child. Clicking
  blank space in the root produced the volume name. A blank desktop gave
  guest error -50. Treat this as unknown, even if the screen looks empty.
- With SimpleText in front the query could still return Alpine. Foreground
  snapshots agreed before and after. The APP log briefly recorded Finder
  then SimpleText during the query, unlike adjacent idle samples. That
  does not establish a visible focus change or prove an absence of effects.

Before using this to pace Cmd-O, test dropped keys and modal dialogs, compare
against equal delays without querying, and verify an independent visual change
and the resulting window. Keep agent-free tests for unmodified systems.

## Implementation plan for [tracker #289](https://github.com/khawkins98/SheepStation/issues/289)

The first deliverable is an experiment with a stop condition. The inspector
can proceed independently while the selection query remains experimental.
The following work is proposed and unmeasured.

### 1. Qualify observation before using it to drive input

Use a non-gating developer probe outside scored runners. Recreate the disc above
from generated folders and the opt-in agent. Record the build identity, guest
versions, VM policy and actual state, medium, profile, input method, view and
slot generation. Start with the measured configuration. Repeat with VM off
before extending any claim to that configuration.

Run paired trials with identical starting state and input. In one arm issue
the read, in the other wait for the same elapsed time without issuing it.
Alternate order using a preceding calibration for control-first trials.
Log actual elapsed times and report mismatches. Keep host observations the
same in both arms. Include an agent-absent baseline. Start with ten pairs
per foreground context in icon and list views. Report counts and latencies,
not a blanket reliability claim.

| Scenario | Positive control | Failure to detect |
|---|---|---|
| Finder foreground | Select Alpha by click and by typing. Verify its highlight in the captured guest region. | Alpine selected after omitting a key, wrong Twin parent, or a stale selection after changing folders |
| SimpleText foreground | A harmless character appears once in a new disposable document. | Lost, duplicated or redirected character even when before and after foreground snapshots agree |
| Modal dialog | A disposable Save dialog receives a character in its focused name field. Cancel without saving. | Finder receives input or an Open is attempted under the dialog |
| No selected child | Contrast a visibly selected child with blank space, newly opened folder and blank desktop. | Treating a parent, volume, timeout or error as an empty list |
| Multiple items | Select All in the known four-item root and verify the four names. | An over-limit fixture or truncated reply looks complete |

Capture the pre-input and post-input guest regions, host window and process
observations, application log transitions, query status and input timestamps.
Use a separate known wrong-target case to check that the recipient detector
actually rejects it. A transient process log alone cannot prove input routing.
If any query changes the recipient, causes a modal interaction, or leaves
delivery unresolved, retain explicit diagnostics only. Investigate any
control failure before attributing a difference to the query.

### 2. Harden the optional read

Keep the bounded guest implementation in `sheepstation_agent.c` and the
host parser in `guest_agent_bridge.cpp`. Add a typed Python wrapper in
`sse2e/rpc.py` and a matching Rust wrapper if exposed there. Preserve the
cooperative trust marker. Test old host and guest combinations, unarmed and
absent agents, expired sessions, malformed lengths, MacRoman names, timeout,
truncation, and restart or restore during a request. Discard old responses on
generation change. Do not retry by activating Finder.

Only an explicit successful complete zero-count result represents empty.
Report partial results for inspection only. Keep the raw error for -50.
Do not infer a folder ID from a window title. Establish the expected
volume and parent independently from the generated fixture and current
mount, or return unknown. A general mapping from arbitrary Finder windows
to directories remains an open question.

### 3. Extend the existing inspector

In `sse2e/inspect_ui.py`, use one structured record for text and proposed
`--json` output. Preserve existing snapshot-only operation. Add a separate
explicit selection option for an authorized owning session. Respect owner
refusal from a separate CLI process and support offline evidence without
acquiring control. Use native frame capture for `--out` where authorized.
Reject overlays across a session or display change. Label separately sampled
observations with source and time.

Test in `tests/test_inspect_ui.py` with VNC disabled, agent absent, partial
UI data, a disabled menu item, a non-front dialog and stale frame geometry.
Update `AGENT-API.md` and the guest-agent design before promoting the read.

### 4. Pilot one folder open outside gates

Mirror the [open_item sequence](../../SheepShaver/e2e/sse2e/finder.py)
in a developer probe. First log what the new check would decide without
changing the existing wait. Only after step 1 qualifies the specific context
may the opt-in pilot send Cmd-O on a complete single identity match, fresh
Finder ownership, expected active window, independent highlight and no modal
blocker. Bound the wait by the caller deadline. On ambiguity stop and retain
evidence. Never fall through to a blind Open after a failed check.

Require a fresh transition to the expected child window. Suppress Cmd-O in
a negative control with the same matching selection and require the outcome
check to fail. Keep ordinary gates and benchmarks free of agent dependencies.
Report each configuration and decision on #289. Use the
[gate selection rules](../../CONTRIBUTING.md#build-and-gate-selection)
for each landing diff. Synchronize `READINESS-WAITS.md` if a wait changes.

### 5. Migrate the tooling suites as each capability lands

Use the [initial call-site inventory](FINDER-AUTOMATION-INVENTORY.md) alongside step 1. Migrate each qualified capability through the shared helpers and their callers in the same change or a linked follow-up. The cooperative read can remain diagnostic-only without blocking migration to host-observed checks.

- [ ] **Inventory and track coverage.** Record each active workflow, call site, existing wait or shortcut, available observation, replacement, status, PR and validation evidence. Trace shared callers as well as direct input. Search for `FINDER_SELECT_SETTLE`, `finder_open`, `super-o`, type-to-select sequences, coordinate clicks and fixed sleeps. Distinguish readiness waits from input pacing, timing measurements and intentional input tests.
- [ ] **Shared helpers and agent workflows.** Move Finder, application launch, menu and dialog helpers onto common state checks, bounded waits and failure diagnostics. Update the CLI, agent recipes, ad hoc scripts and examples to use them. Preserve explicit physical gestures where delivery is under test.
- [ ] **E2E and CI.** Migrate eligible smoke, installer, application, network, printer and device journeys in batches. Start with Finder Open, AppleWorks, Photoshop and network fetch. Confirm inherited changes in runners that already use the shared helpers.
- [ ] **Other suites.** Cover API compatibility, guest testbench, game census, diagnostics and workload setup. Keep measurement intervals free of added queries and preserve independent reference paths. Record why each exception remains necessary and where it is tested.
- [ ] **Retire superseded paths.** Remove redundant waits and duplicate helpers after validating callers. Add a regression check for new unreviewed blind Finder Open sequences, with fixtures for a detected bypass and an intentional input test. Update the runner inventory, readiness notes and agent documentation.

For each batch, compare the same journey before and after on the same configuration. Include a normal success and a deliberately wrong target, lost input or unexpected dialog. Check the actual outcome and failure evidence. Exercise the agent-absent, VNC-disabled path. Record which runs remain unmeasured.

Track the following batches on #289. A shared implementation change counts
for a caller only once its behavior has been verified.

| Batch | Starting points | Evidence for completion |
|---|---|---|
| Shared API and ad hoc usage | `sse2e/finder.py`, `uidump.py`, `driver.py`, `menus.py`, `file_dialog.py`, `inspect_ui.py`, `AGENT-API.md` | Tests cover delayed readiness, wrong focus, disabled controls and explicit unavailability. Agent examples run without VNC. |
| Product journeys | `run_finder_open_smoke.py`, `run_appleworks_smoke.py`, `run_photoshop_smoke.py`, `run_net_fetch_922.py`, installer and device runners | Verify the expected window or process independently. A failed action captures the actual front window, menu state and relevant frame region where available. |
| Compatibility and diagnostics | `tools/api-compat/`, `tools/guest-testbench/`, `tools/guest-file-mapping-probe/`, `tools/diagnostics/` under SheepShaver | Confirm setup reaches the expected target while preserving each suite's own result checks. |
| Workloads and reference runs | `run_bench_suite.py`, workload drivers, input fidelity tests and QEMU comparisons | Validate setup separately. Preserve timing boundaries, intended input and reference independence. |

Close only when the inventory has no unclassified callers, all eligible
workflows have verified migrations, and exceptions include a rationale,
test coverage and a follow-up issue for any temporary deferral.
