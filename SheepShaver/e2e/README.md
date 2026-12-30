# SheepShaver E2E VNC harness

> ### 🛡 Your disks are never modified
> Every run boots an **isolated config** — its own throwaway prefs (never your
> `~/.sheepshaver_prefs`) and, for disk scenarios, a **pristine per-run `clonefile` copy** of the disk
> image. **The master image is never opened for write**, so it cannot be dirtied or corrupted — even
> if a run is force-killed (the dirty copy is simply discarded). Read-only ISO scenarios can't be
> dirtied at all. Each run also *drives and asserts a clean guest shutdown*. The run prints a
> `🛡 disk-safety: booting a pristine per-run copy …` line so you can see it every time.

A scriptable, system-level regression gate that boots SheepShaver from a **repo-tracked isolated
config** (never your `~/.sheepshaver_prefs`) and checks the emulator actually works end-to-end. It
complements `make test-jit` / `NS_JIT_VERIFY` (which test the JIT *per-instruction*) at the layer
they can't reach: "does it still boot to the Finder, run, and shut down cleanly after my change?"

## Live session restore regressions

Run these separately from the offline tests with a diagnostic build and the e2e
Python dependencies. From `SheepShaver/e2e`, use an installed writable 9.2.2
system as the clone source. The Shared Folder test uses the W3 canonical fixture.

```sh
../tools/ns-boot-lock.sh shared --purpose work-restore -- python3 run_work_disk_restore.py /path/to/installed.dsk
../tools/ns-boot-lock.sh shared --purpose extfs-restore -- python3 run_extfs_restore.py
```

The Work Disk test boots with a disk and repeats with a runtime attachment.
Each case saves twice and restores twice. The guest File Manager checks the
previous file and writes another. After the final guest shutdown, the test
checks all three files in the private HFS image.
The Shared Folder test checks that an open file survives a refused delete and
that closing the fork allows deletion. Both tests run at the engine
level and leave the app buttons untested.

## Native NVRAM creation and launch transport

`silicon-sheep --nvram-exec --bundle ABSOLUTE_DIR
(--create | --device ID | --legacy) -- PROGRAM [ARG ...]` is the non-GUI
transport for the app's Rust `begin_new_device`, `admit_launch` and
`inherit_for_command` boundaries. The bundle must already be a canonical
directory. `--create` explicitly reserves a new namespace and publishes only
the three typed creation records; it never writes Store or guest bytes.
`--device ID` admits an existing binding; `--legacy` refuses any native
namespace. Missing or damaged native state is never recreated at launch.

The child receives `SHEEP_NVRAM_HANDOFF`, a JSON object with `schema: 1`, the
canonical `bundle`, `device` (null for legacy), and an `engine_args` string
array. Native arguments include the dedicated inherited transition FD, at least
64. A child launcher must preserve that FD with `pass_fds` through every relay
and forward the argument array without shell interpolation. That includes the boot
admission wrappers `sheep boot` runs under (`ns-host-lease` -> `ns-boot-lock.sh` ->
`ns_flock.py run`), which spawn with `close_fds=False`. A wrapper that closed it made
`make e2e` refuse with `check=transition-fd-not-open` ([#81](https://github.com/khawkins98/SheepStation/issues/81));
`SheepShaver/tools/tests/test_ns_host_lease.py` (`LaunchFdRelayTests`) pins the relay. The transport holds
the same close-only storage lease until the child ends; a surviving engine
retains its inherited holder if the parent dies. A caller must not turn this
transport into an unlock/reacquire sequence between guest Restart launches.

The handoff is an admission snapshot. The engine still validates its actual
lock, namespace, receipt and Store. The transport emits no durability receipt;
a child exit 0 establishes no guest result. Its exit code is the child's code
(128 + signal for a signalled child), or 2 with `NVRAM-EXEC: REFUSED` before a
child can launch. Launch failure preserves partial creation for inspection.
Rust unit tests in the ordinary SheepStation CI suite execute a child process
to check the actual inherited inode, competing-lock refusal, metadata-only
creation, explicit binding and legacy no-import. No guest runs in those tests.

## Native NVRAM regression lane

Run `make e2e-nvram SYSTEM=<installed universal 9.2.2 disk>` from SheepShaver/.
To measure a packaged release, pass its actual launcher and engine (paths without spaces):

```sh
make e2e-nvram SYSTEM=/path/to/installed-922.dsk \
  NVRAM_ARGS="--backend app --app /path/SheepStation.app/Contents/MacOS/SheepStation --engine /path/SheepStation.app/Contents/MacOS/SheepShaver"
```

`--app` alone retains the checkout engine. `--engine` is app-backend-only and propagates
through every stage and reset worker; the plan hashes that selected file and lease guards
require its exact process path. The launcher selects bundled Python from its own app location;
engine selection alone does not establish which Python ran.

`NVRAM_ARGS="--artifacts /absolute/new/directory --stages health green"` selects
a finite subset; the default runs all ten stages sequentially.
An UNMEASURED stage does not hide later independent stages. Every stage keeps
its own result, and the final order is FAIL, then UNMEASURED, then PASS. A
positive AF0/fatal guest error stops further boots. Fault cases whose preceding
health stage was not measured remain UNMEASURED rather than inventing a baseline.
The shared Rust creator above holds the typed bundle lease through each stage. The engine alone
creates the Store. `run_nvram.py` reuses the installed-target health judge and
the Appearance/Restart/fresh-process hilite journey, with explicit maintained
observer hooks rather than replacing functions at runtime. The judge scores the guest Shut Down
only when its caller asks (`score_shutdown=True`: the check's own `main()`, so also the
`e2e-nvram` `health` stage, [#2957](https://github.com/khawkins98/NewSheep/issues/2957)). The other `run_nvram.py` stages shut down through the hilite
`Run.shutdown`, which already fails a non-zero exit or a missing POWERDOWN.

Stages: `health`, `green`, `black`, `crash`, `one-bank`, `both-banks`,
`missing-store`, `host-corruption`, `legacy-no-import`, `wire-off`. Fault cases
need a preceding `health` in the same invocation. Their stopped test copies
retain the same diagnostic identity, then inject only the named corruption;
this is not the app's Duplicate operation or a product recovery path. Bank
faults recompute only the outer envelope hash, so the real bank validator owns
the decision. Host corruption deliberately leaves that hash wrong. Refusal
cases launch the actual product launcher/engine, require exit 70 before
OFCI/READY and prove the metadata/Store bytes were preserved. No guest CPU is
expected to start in these cases.

Each stage retains its launch command, exact lease identity and run records,
UI snapshots, monitor errors and storage witness. Initial native health requires
lavender and a readable nonzero native service. Green and Black require both
the existing guest persistence verdict and the independently decoded selected
APL field. Black also requires the positive owner receipt, since null-service
readback is Black too. Crash coverage is bounded to valid old-or-new Store and
healthy readback, not a guarantee that the newest UI change was checkpointed.
Legacy coverage boots and shuts down with no native namespace before explicit
new-device creation, then checks the same HOME's legacy XPRAM remains unchanged.
The master disk is never launched writable. Source, binary and input hashes are
checked around the lane; commit edits before running it.

Exit 0 PASS, 1 FAIL, 3 UNMEASURED; CLI usage/admission refusal is 2. Missing
assets and identity loss cannot score a guest result. The dedicated gate is
`NVRAM_SYSTEM=<disk> tools/gates.sh nvram`. Offline transport/reader tests are
collected by normal `make e2e-test`, and creator/admission tests by Rust CI.
Use `NVRAM_ARGS="--backend app --artifacts DIR"` to run the same stages through
SheepStation's production creation/launch/settings backend. Eligible new Macs
must receive native NVRAM by default; `wire-off` explicitly opts out, and
`legacy-no-import` enables the actual Remember PRAM settings control after a
clean legacy launch. App-supervised Restart resets in-process on the same emulator PID
([#3360](https://github.com/khawkins98/NewSheep/issues/3360)/[#3411](https://github.com/khawkins98/NewSheep/issues/3411)): it is proved by authentic guest RESET and Cuda unwind on the same slot boot log
and live PID, followed by post-reset 9.2.2 `[READY]` and an independent post-restart service
reading. The
monitor stops app boots inside the 360-second ceiling even though ordinary
interactive app launches have no slot timeout.
The target selects exclusive boot admission for this backend: app prefs retain
their creation-time VNC port, so later launches from separate private libraries
can otherwise collide. The sheep backend keeps shared admission. This is
resource ownership, not a timing or benchmark claim.

The packaged golden `console-lifecycle` stage also requests passive, nonce-paired
service snapshots before and after Restart, then checks the stopped Store and
engine creation receipt. Its `--native-nvram off` variant requires measured
null service and does not read a retained damaged namespace. Genesis receipt
generation 1 is distinct from the current Store generation. Missing/stale
witnesses stay UNMEASURED, not a synthetic zero or a persistence PASS.

The golden Console lifecycle explicitly arms `NS_NVRAM_SERVICE_WITNESS=1` for
passive, nonce-paired UIDUMP reads with either Remember PRAM settings choice.
This diagnostic samples the same typed guest service chain with the wire Off;
it enables no device and writes no guest state. An omitted or unavailable field
is UNMEASURED, distinct from a readable zero. Default snapshots retain their
existing omission unless the native wire or this explicit witness is enabled.

Physical hardware mapping, a unique winning persistence
reader, other ROM/VM arms and a user reset remedy are outside its contract.

## Native NVRAM on the ordinary 9.2.2 lanes

Owner: `sse2e/native_nvram.py`; contract and witnesses:
[TESTING](../../docs/TESTING.md#native-nvram-on-the-ordinary-922-lanes). A runner adopts it with
`native_nvram.add_argument(parser)`, then either `wrap()`s itself under the shared creator
(when on and no `SHEEP_NVRAM_HANDOFF` is present) or takes `launch_inputs(mode)`: env
overlays, trailing engine arguments and the one FD for `Popen(pass_fds=...)`. After the run,
`witness()` and `store_witness()` decide whether the arm was real. Explicit caller-supplied
`--nvram-*` arguments (the `e2e-nvram` stages) bypass all of this. `NS_NVRAM_CREATOR` points
at a different creator binary (tests use a stub).

Native NVRAM on by default: `make e2e`, `make e2e-newworld` (`auto`, `*-v0228` functional runs
only), `make e2e-installed-target`, `make e2e-audio-922`, `make e2e-sound-panel-922`,
`make e2e-simpletext-922`, `make e2e-net-fetch-922`, `make e2e-ati-video` (`auto`,
`*-v0228` profile), `make e2e-newworld-coherent-vmon`, `make e2e-newworld-photoshop`
and `make e2e-newworld-native-install` (`auto`: 9.2.2 resolves to v02.28 with the
device on). `SlotRunner(native=...)` carries the inputs for slot-runner lanes. Already on
through app creation: the golden path, `e2e-nvram --backend app`, the SheepStation
packaged install and WebView guest lanes (eligible new Macs default on in `create_vm`). The
import, optical, software-stage, shared-folder and exchange/removable-disk lanes now also
check it: on a Mac the lane created, `native_nvram.app_default_witness()` requires an
enabled `native_nvram_device` in the stored profile and the `OWNER admitted` line in that
boot's log, and raises `AcceptanceError` otherwise (written to `native-nvram.json`). Off on purpose:

| Lane | Why it stays off |
|---|---|
| `e2e-pram-roundtrip` | ROM 1.1 / 8.6 and specifically the legacy XPRAM file |
| `e2e-net-vde-922` | Standalone default-GMAC VDE lane with the legacy wire, one private clone and one private switch. |
| `e2e-newworld-restart` | `newworld-e2e` (v02.27); native wire admits only v02.28 (same-PID Restart itself is supported on v02.28 since [#3411](https://github.com/khawkins98/NewSheep/issues/3411)) |
| `e2e-newworld-persistence`, `e2e-hle-disk`, `e2e-writable-volumes`, `e2e-newworld-bench` | 9.2.1-era v02.27 profiles; the engine admits only v02.28 |
| `e2e-finder-open`, `e2e-modifier-fidelity`, `e2e-guest-layout-fidelity`, `e2e-uidump-live*`, `e2e-oldworld`, `e2e-bench`, `e2e-workload`, `e2e-disk-repair` | OldWorld/8.6 assets |
| `e2e-newworld-photoshop-vmoff` and direct `v02.27` Photoshop VM-on | The `-vmoff` smoke retains its expected-failure arm ([#1898](https://github.com/khawkins98/NewSheep/issues/1898)). The native wire admits only `v02.28` |
| `e2e-newworld-workload`, `e2e-newworld-appleworks`, every `-aa`/`-ab`/`-profile` target, `e2e-rage128ps-*` | Forced-zero VM regime or shared timing history and baselines |
| `e2e-siliconsheep-combined-compat` | Legacy combined storage; the product makes it ineligible |

## Hiding the emulator window

Slot-runner lanes (`sse2e.session.SlotRunner`, for example `run_net_fetch_922.py` and
`run_apps_922.py`) open the emulator's SDL window by default. For unattended runs, set
`NS_E2E_HIDE_WINDOW=1` in the host environment. The runner then launches the guest with
`NS_SDL_HIDE_WINDOW=1`, which hides only the native window: VNC input, the VNC modifier profile
and capture are unchanged, and an explicit `NS_SILICONSHEEP_SHOW_SDL=1` still shows it. The boot
log records the intent as `[WINDOW] intent requested_visible=0 source=NS_SDL_HIDE_WINDOW=1`.
Any value other than `1` is refused, as is the opt-in on a measured (timing) launch, because hidden
and visible timing rows are not comparable. Do not hide the window with `NS_SILICONSHEEP_CONSOLE=1`
instead: that also switches VNC to the SheepStation macOS modifier profile, which changes the
test's input arm ([#3656](https://github.com/khawkins98/NewSheep/issues/3656)).

The release-baseline lifecycle lanes (`run_newworld.py`, so `make e2e`, `e2e-newworld`,
`e2e-audio-922` and the other lanes that delegate to it, plus `run_newworld_persistence.py`)
apply the same rule ([#3672](https://github.com/khawkins98/NewSheep/issues/3672)). A functional run adds the `--env NS_SDL_HIDE_WINDOW=1` overlay, which
`timing.json` records in `env_overlays`, `baseline_deviations` and `"window"`. A measured run
(timing, A/B, observer, calibration or `--host-exclusive`) refuses the request before launch. The
harness then removes the consumed `NS_E2E_HIDE_WINDOW` from what the release baseline and the
emulator child see, the same way `run_audio_922.py` handles `NS_E2E_CENSUS_PROFILE` (PK-14). The
baseline still refuses every other ambient `NS_*` control, and `sheep baseline`, which launches
nothing and so cannot honour the request, still refuses it too.

## VNC text-entry contract

`RpcConsole` (`shm`, the default console transport in `sse2e/console_frame.py`) and the legacy `Vnc`
adapter share the same US keyboard position contract for printable ASCII. `type_text` sends one
key press per character and retains the caller's per-character delay (including `.01` seconds).
Uppercase letters and shifted punctuation use explicit Shift chords. For example, `|` sends Shift
down, Backslash down, Backslash up, Shift up. Keeping explicit base-key chords avoids SDL server
case folding and double-Shift issues under legacy VNC (`force_caps=True`).

This assumes a US guest layout, Caps Lock off and no held modifiers. Unicode
and other layouts are outside this contract. For explicit input, `key`,
`key_down` and `key_up` accept shifted punctuation by glyph or keysym name
(such as `bar`), as well as `shift-backslash` and the legacy `shift-bslash` alias.
Use `minus` inside chords because a hyphen separates keys. Unknown names
raise `ValueError` locally so the same connection remains usable. Under legacy
`force_caps=True`, multi-key inputs such as `A-B` and `N-1` also avoid uppercase
single-character coercion.
Single uppercase keys and `type_text_with_modifier` retain their raw client
semantics.

Legacy RFB wire tests (`test_vnc_text_wire.py` and sibling `test_vnc*.py` suites)
were retired in Wave 4 (#156) once `RpcConsole` (`shm`: C2.0 RPC + `CONSOLE_FRAME` SHM)
replaced `vncdotool` as the default console transport. Run `make e2e-test` for the
offline harness gate (including `tests/test_rpc_console_frame.py`).

## AppleTalk Echo and Restart over private VDE (9.2.2)

```sh
make -C SheepShaver e2e-net-vde-922 SYSTEM=/path/to/installed-922.dsk
```

This opt-in lane uses the installed v02.28 product profile at 256 MiB with Coherent
Memory, guest VM active and the default Apple GMAC adapter. It requires a local
`vde_switch`, a VDE-enabled SheepShaver build and the owned 9.2.2 system disk and
ROM. The lane clones the disk, disables Software Update's schedule on the clone,
and boots with native NVRAM off and `fastappletalk=false`. The switch and host
peer use a private socket directory. The harness disables host clipboard sharing.

It opens AppleTalk from the installed System Folder, sends a fresh challenge
from the isolated peer, and requires a complete guest response with that token
and matching GMAC VDE RX and TX receipts. It repeats after Finder **Special >
Restart** on the same emulator PID and lease, then requires Finder **Special >
Shut Down**, guest power-down acknowledgement, balanced VDE handles, clean exit
and measured clean DSErr. The guest VM Gestalt and DSErr are sampled in both
generations.

Missing inputs or unqualified instrumentation report UNMEASURED. A mismatched
run or peer receipt refuses the verdict. The output names the retained result,
slot launch and peer logs. Set `E2E_NET_VDE_ARGS="--artifact-dir /path/to/new-dir"`
to choose the receipt directory. The lane covers one guest and its host peer.
Two-guest discovery and AFP, inbound TCP and switch replacement remain open in
[#3580](https://github.com/khawkins98/NewSheep/issues/3580).

## Local HTTP fetch (9.2.2)

`make -C SheepShaver e2e-net-fetch-922 SYSTEM=/path/to/installed-922.dsk`
starts a loopback-only HTTP fixture and boots a private copy through
`newworld-native-product-v0228` (default GMAC/slirp, default VM policy; [#3451](https://github.com/khawkins98/NewSheep/issues/3451)).
Native NVRAM defaults ON through the shared production creator; the target builds
that creator first. `NATIVE_NVRAM=off` (direct runner: `--native-nvram off`) keeps
the earlier wire-off launch and skips the creator build. Missing creator/tooling
reports UNMEASURED with a remedy. PASS additionally requires this boot's native
OWNER witness and a valid selected bank in its stopped Store; neither replaces
the HTTP token checks or establishes which settings source the guest reads.
HTTP success is authoritative at the loopback fixture: it must record an exact
`GET /fetch-TOKEN`, status 200 and a completed response write/flush with this
run's response token, byte count and body SHA256. Health, stale paths, partial
writes and wrong response identities cannot pass. This proves the HTTP response
was sent; it does not assert that every body pixel painted. The page uses no
external resources or DNS.

The lane records the VNC key-call sequence and attempts a fresh UIDUMP read of
a unique focused live TE address edit. A readable contradictory edit refuses;
IE's custom address controls may be unexposed, in which case completed VNC input
plus the exact server response is the explicit fallback. UIDUMP records the
nonce-bearing page title when readable. Screenshots and first-64-per-direction
GMAC TCP traces remain advisory artifacts. OCR is not used and Tesseract is not
required. Loss of the exact live lease still refuses every guest operation.

Before boot the lane sets IE's home page on its private clone to `about:blank`
(`--ie-home-page blank`, the default; `sse2e/guest_ie_homepage.py`). The installed home page,
`livepage.apple.com`, cannot load through slirp, and IE opens with a modal "Security failure"
Error. Launch then requires an ordinary IE document and sends IE no key. Any startup modal stops
the run UNMEASURED and is retained as `ie-startup-modal.json` ([#3608](https://github.com/khawkins98/NewSheep/issues/3608)). The verdict line says
`ie_home=`; `as-installed` boots the home page unedited. The edit accepts only the exact
installed `http://livepage.apple.com/` record. A disk whose IE home page was changed stops
UNMEASURED before boot (`cannot apply --ie-home-page blank`); use `as-installed` for such a disk.

The source needs the bundled IE5 and TCP/IP set to DHCP. The lane follows the default VM policy
and checks that its `[VM-STATE]` receipts agree with the published `policy=` (guest-controlled with
VM started when the disk asks for it, or hybrid with a decline; `--coherent-vmon` pins explicit
`NS_M18_GUEST_VM_OFF=0`). The default Finder path
is `untitled/Applications (Mac OS 9)/Internet Explorer 5`; override the volume or
folder names with `E2E_NET_FETCH_ARGS='--browser-path "Volume/Applications (Mac OS 9)/Internet Explorer 5"'`.
No maintainer disk path is built into the lane. Use `--gmac-off` in that variable
for the negative control: a current UIDUMP connection-error dialog must name the
exact token, the server must remain live, and no target GET may arrive. No GET
alone cannot pass; unavailable error text is UNMEASURED. IE draws that message
in a static item with empty DITL text, so only the control arm launches with
`NS_UI_DIALOG_TEXT=1` and asks for `dialogText: static-v1` on its post-submit
frames. The token counts only from a COMPLETE, nonce-bound reply for the front
Error DialogPtr (`uidump.qualified_dialog_text`); each frame's
`*.observation.json` records the reply's status, reason and any refusal ([#3643](https://github.com/khawkins98/NewSheep/issues/3643)).
The positive arm never requests dialog text. Historical [#2675](https://github.com/khawkins98/NewSheep/issues/2675)
acceptance used three default runs and one control under its earlier OCR contract;
that evidence is not retroactively qualified by the receipt scorer.

The make target owns shared boot admission; direct Python invocation requires
`tools/ns-boot-lock.sh shared --purpose "#2675 local fetch" -- ...`.
`--slot N` selects a slot (default 6). The harness drives the guest over the native console transport (`shm`/`RpcConsole`; engine-side VNC was removed in #173) and bounds it to 360 seconds
per guest, with exact lease/PID/start/run binding and canonical load recording. The emulator
still opens its SDL window unless `NS_E2E_HIDE_WINDOW=1` is set (see
[Hiding the emulator window](#hiding-the-emulator-window)).
Durations are unqualified. It requires the normal emulator build/e2e venv and
proprietary installed media; native ON also needs the shared creator build tooling.
`--artifact-dir DIR` must name a new directory and retains the HTML, JSONL server
log, input echo, UIDUMP observations, advisory PNGs, launch/lease/prefs, original emulator/wrapper logs, load
record and result. Failed private clones remain for investigation; green clones
are removed. PASS also requires authentic powerdown, clean sampled guest AF0 and
an unchanged source hash. Missing run identity is FATAL-HARNESS, never a guest
failure. This lane qualifies plaintext local HTTP only, not internet availability,
DNS, HTTPS, search, VDE, AppleTalk, VM-on or browser compatibility in general.

## The golden path

The configuration a real user gets — **New World ROM, Mac OS 9.2, USB input, hardware cursor, driven
through the SheepStation Console.** If this passes, what people actually do works. Everything else in
this directory tests a *variation* on it ([#830](https://github.com/khawkins98/NewSheep/issues/830)).

```bash
make e2e-golden-path                                        # every stage, roughly 10–20 minutes
make e2e-golden-path GOLDEN_ARGS="--list"                   # what the stages are
make e2e-golden-path GOLDEN_ARGS="--stage console-lifecycle --library /path/to/VMs"
```

`tools/gates.sh golden` runs `sheep doctor --require golden` first. For a run that includes
`create`, doctor checks free bytes on the filesystem that will contain the VM library. It reads
the system-disk size and safety headroom from the SheepStation wizard source, and uses
`NS_GOLDEN_ARGS` to locate `--work` or `--library` (or the default `/tmp` work area). A shortfall
prints the exact required and available bytes before the wizard starts. This is a point-in-time
admission check; the wizard repeats it at disk creation because other processes can consume space.

`--all` includes `console-interaction`; it is a required green stage, not a parked expected failure.
That stage observes and dismisses Mac OS Setup Assistant if the delayed Startup Item appears. It
waits while the assistant explicitly reports that it is gathering system information: its window
exists before its initialization worker is ready, and sending quit input in that interval can crash
the guest rather than test the Console lifecycle. After the harness's own Cmd-Q, only an
authoritative post-request log record of Setup Assistant's untitled app-modal quit flow permits at
most two Return acknowledgements while that modal starves the UI snapshot hook; requiring a
snapshot of the button would deadlock on the button that must restore snapshots.
The stage then proves four intrinsic guest
framebuffer modes plus sustained input/frame activity and closes the same Console through authentic
guest POWERDOWN. Read the per-stage verdicts and structured evidence in
`<work>/artifacts/golden-path.json` before attributing a red chain to a particular stage.

It is **a list of stages, not one test**: create → install → return → shared-folder →
console-interaction → console-lifecycle. Each runs alone against an existing library, or the whole
chain runs in order. That matters because the chain costs several guest boots — when a stage fails,
the runner prints the exact command to re-run *that* stage rather than the twenty minutes before it.

For the return/Console lifecycle family and Console interaction/live phases,
`NS_PHASE_ARTIFACT_ROOT` selects the screenshot/JSON directory. Without it these
phases retain the library parent's `artifacts` directory. Set a distinct directory
for each continuation and keep a private whole-library parent: the override does
not allocate a unique run or protect against two callers choosing the same path.
The offline `artifact-root.test.ts` controls execute both specs' real directory
initialization and verify that a prior capture sentinel remains byte-identical.


`console-live` is deliberately not a stage: `console-interaction` runs the same assertions and then
more, including authentic shutdown, so including both would cost a boot and prove nothing extra. It
remains available as a phase for anyone debugging the transport alone.

The 13 packaged-WebView variations are also runnable by name:

| Command | Variation / prerequisite |
|---|---|
| `make e2e-webview-ati-resize` | Native ATI (`Rage128Ps`) + Follow Window Size Console: four real native window resizes proving 1:1 canvas geometry, opaque framebuffer presentation parity, guest input, and authentic shutdown on a disposable managed 9.2.2 import (see [Native ATI window resize](#native-ati-window-resize)). |
| `make e2e-webview-standard-resize` | Standard Display (`adapter=default`, Follow On) Console resolution choice/no-op and four-switch journey; refuses ATI-owned arms. |
| `make e2e-webview-ati-settings` | Assets-free Configuration persistence for Default Display, Rage 128, R100, and Rage128Ps Automatic/CPU-only host-renderer choices; no guest boot. |
| `make e2e-webview-host-3d-policy` | Disposable managed 9.2.2 import; through packaged Configuration, disable incompatible Follow Window Size and select Rage128Ps, then prove stale diagnostics cannot defeat Automatic Metal/queue selection and CPU-only suppresses the queue. Functional policy evidence only, not timing. |
| `make e2e-webview-install-completion` | Disposable copy of `NS_E2E_NEWWORLD_IMPORT` (default `macos922-import-source.dsk`) + `iso-922`: qualify the managed import over its owned SDL3 console, prove dialog/graphics cancellation and startup-error recovery, check that repair offers no first-start Guest Tools disc, then confirm **Eject CD & Start Mac** and require automatic disk boot to 9.2.2 Finder and authentic shutdown. |
| `make e2e-webview-launch-recovery` | Inject one asynchronous frontend Start rejection, dismiss its persistent error toast, prove the actionable banner remains, then Retry into exactly one leased emulator and VM-scoped Console. |
| `make e2e-webview-shutdown-stall` | [#3013](https://github.com/khawkins98/NewSheep/issues/3013): on an as-installed import with the guest clock pinned by `NS_RTC_EPOCH`, `NS_SHUTDOWN_STALL_EXPECT=stall` proves a Library Shut Down during the weekly Software Update check shows the Software Update notice in the Library and Console after the 60 s bound (never before) and that its Force Stop goes through the confirmation; `healthy` proves a Shut Down at a non-firing time stops the Mac with no notice. Missing/invalid `NS_SHUTDOWN_STALL_EXPECT` (`stall\|healthy`) or numeric `NS_RTC_EPOCH` refuses upfront as `UNMEASURED` (exit `4`). On `macos922-import-source.dsk` (`'scpp' 1756` weekly Sat from `18:07`, `mask=0x0020`), `NS_SHUTDOWN_STALL_EXPECT=stall NS_RTC_EPOCH=3877531200` (Sat `2026-11-14 20:00:00`) and `NS_SHUTDOWN_STALL_EXPECT=healthy NS_RTC_EPOCH=3879103029` (Thu `2026-12-03 00:37:09`) are both live-verified ([#3709](https://github.com/khawkins98/NewSheep/issues/3709)). |
| `make e2e-webview-console-optical` | Console insert/use/guest-first eject, running-Mac `#force-eject-confirm` Cancel and Force Eject, and stopped-Mac Settings no-dialog eject with an isolated managed 9.2.2 import and `iso-922`. |
| `make e2e-webview-console-exchange` | Guest-authored Exchange Disk copy and Console activity against an isolated managed import. |
| `make e2e-webview-console-routing` | Two live guests: input, window origins, close/reopen, stop, and deletion remain VM-scoped. Native Spaces remain [#792](https://github.com/khawkins98/NewSheep/issues/792)'s physical-display scope. |
| `make e2e-webview-console-settings` | Split settings-drawer panel against a live guest: prove state is divided correctly and the drawer leaves the Console usable afterward. |
| `make e2e-webview-console-performance` | Functional transport-ownership/native-fallback assertions plus two boot treatments wrapped in exclusive boot admission (`ns-host-lease exclusive`) and `/tmp/ns-gui-lock` for diagnostic CPU samples. |

Run `make e2e-webview-variations` to list them. All 11 guest-booting phases (`ati-settings` is
assets-free with no guest boot) use
`NS_E2E_NEWWORLD_IMPORT` (or `WEBVIEW_VARIATION_ARGS="--source …"`) only as a pristine source;
the runner imports a disposable product-owned copy and verifies the source hash afterward.
`console-close` is owned by the stronger golden-path `return` stage, and `console-live` by
`console-interaction`; those two aliases remain useful for debugging but are not duplicate gates.

The assets this needs — Apple ROMs, Mac OS media — **cannot be redistributed**, so it cannot run
everywhere and hosted CI can never run it. `sheep doctor` reports which tiers this machine can run.

For a focused phase whose host prerequisites are unstable, `run_phase_attempt.py` provides the
shared bounded attempt envelope documented in [`docs/TESTING.md`](../../docs/TESTING.md). It creates
attempt-private disks/trees, sockets, an inherited bound listener, app data, and artifacts; streams
child output; fsyncs an
append-only receipt; and permits no more than one positively controlled pre-product infrastructure
retry. The phase remains responsible for authentic product observables and its structured result.
Run the process controls with `make test-phase-attempt-e2e`; the assets-free packaged
`e2e-webview-ati-settings` variation is the representative product orchestrator. Portable cleanup
measures only the declared process group and marks detached-session descendants `UNMEASURED`.

## Mac OS 9.2.2 reference test images (two-image layout)

Installed-disk suites use a two-image Mac OS 9.2.2 layout (pinned in
[`SheepShaver/tools/assets.toml`](../tools/assets.toml)). Every runner clones its source image per
run (`cp -c`, ensuring owner-write permission on the clone) and never opens the master writable.

- **`disk-ref-922` (`macos922-ref-20261229.dsk`, mode `0644`, 11 partitions, 7,794,071,040 bytes):**
  the unified reference image for app, benchmark, OpenGL, Quake 3 Demo, Photoshop, AppleWorks,
  Audion, Fractal Carbon, ATI census, and `disk-apps-922` targets. It preinstalls CarbonLib 1.6,
  Adobe Photoshop 7.0.1 (empty prefs), AppleWorks 6.2, MacBench 5.0, iTunes 2.0.4 (160 kbps MP3,
  `Fixture.aiff` in library), iMovie 2.0.1 (`/Documents/Synthetic DV`, Tutorial omitted), Quake 3
  Demo (`/Quake 3 Demo/MacQuake3`), `/Benchmarks` (`CINEBENCH 2003`, `Speedometer 4.02`,
  `AltiVec Fractal Carbon`, `Audion 3`, plus `MacBench® 5.0` and `iTunes` aliases), `/Games`
  (`GLTron`, `3D Pinball Demo`), `p8..p11` Deus Ex and Sacrifice partitions, and the stock ATI NDRV
  at offset `162151296`. It uses the blueprint diagnostic wallpaper (`SheepStation Reference`),
  removes the 5 stock Apple Desktop aliases, and places 6 left-column Desktop shortcuts
  (`Benchmarks`, `Games`, `Quake 3 Demo`, `Adobe Photoshop 7.0`, `AppleWorks 6`, `iMovie`).
- **`disk-bench-clean` (`macos922-import-source.dsk`, 2 GiB):** the clean baseline kept separate on
  stock Apple wallpaper so `startup`, `finder-copy` (1,855 System Folder items), and clean-install
  checks match their published baseline. Lanes using `sheep boot --system` automatic ROM discovery
  (`e2e-hilite-persistence`, `e2e-nvram` / `tools/gates.sh nvram`) also require this single-HFS
  image because `disk-ref-922` carries 5 `Apple_HFS` partitions (`p6` and `p8..p11`), which ROM
  discovery refuses fail-closed as ambiguous.

Run `SheepShaver/tools/sheep doctor` (or `sheep resolve disk-ref-922`) to verify local staging.
Override defaults with `NS_SHEEP_DISK_REF_922`, `NS_SHEEP_DISK_APPS_922`, `NS_E2E_APPS922_DISK`,
`NS_E2E_PHOTOSHOP_DISK`, `NS_E2E_APPLEWORKS_DISK`, `NS_RAGE128PS_GAMES_DISK`, or `SYSTEM=<path>`.
Maintainers fetch and unpack the unified image from the private `newsheep-assets` repo:

```bash
python3 nsassets.py fetch macos922-ref-20261229-zst --out /tmp/macos922-ref-20261229.dsk.zst
zstd -d /tmp/macos922-ref-20261229.dsk.zst -o /Users/Shared/macemu/macos922-ref-20261229.dsk
chmod 0644 /Users/Shared/macemu/macos922-ref-20261229.dsk
```

## The toolkit at a glance

**Core scenarios** (each a `make` target + a `run_*.py` entry):

| Target | Scenario | What it does |
|---|---|---|
| `make e2e` | `run_newworld.py --profile newworld-e2e-v0228` | The supported-product lifecycle: boot the read-only universal **Mac OS 9.2.2 ISO** with its own v02.28 ROM (baseline `newworld-922-v0228`) with a fresh private native NVRAM device (`NATIVE_NVRAM=off` for the legacy wire-off launch) → two settled, non-blank **Finder VNC frames** → RPC mouse capture/release → authentic Cuda powerdown → clean exit. Assets resolve through `assets.toml` (`rom-newworld-922`, `iso-922`). The install/Console journey is `e2e-golden-path`. |
| `make e2e-smoke` | `SheepStation` (`pnpm check && pnpm build:ui-test:app && run-tour.sh --all-states`) | Assets-free SheepStation WebView UI tour across all mocked states plus frontend/Rust `pnpm check`; requires no Apple ROM, Mac OS media, or emulator process. |
| `make e2e-nvram` | `run_nvram` | Multi-stage native NVRAM acceptance suite (`NVRAM_SYSTEM=<disk>`): health, Green/Black persistence across same-PID Restart and fresh launch, SIGKILL durability, one-bank fallback, corruption/missing refusals, `legacy-no-import`, `wire-off`, and PRAM reset (`tools/gates.sh nvram`). |
| `make e2e-golden-path` | `run_golden_path` | Full packaged SheepStation golden journey: install 9.2.2 from ISO via WebView/backend → ISO-free target boot → same-PID Restart → live Console lifecycle → authentic Power Down (`tools/gates.sh golden`). |
| `make e2e-installer-canary` | `run_native_atapi_install` | [#2457](https://github.com/khawkins98/NewSheep/issues/2457) native-ATAPI installer canary against `iso-922` / installed target checks. |
| `make e2e-newworld-coherent-vmon` | `run_newworld_virtual_memory --coherent-vmon-lifecycle` | Mac OS 9.2.2 (`v02.28` Coherent Memory) VM-on persistence lifecycle on a private clone with native NVRAM on by default (`#3422` A): toggle Memory Control Panel ON/OFF across same-PID Restart, verify VM Storage/Gestalt, and Shut Down. |
| `make e2e-newworld-restart [E2E_RESTART_ARGS=...]` | `run_newworld_restart --cycles=2` | Repeated same-PID Finder **Special > Restart** reset/scheduler gate on `newworld-e2e` (9.2.1-era v02.27 profile). |
| `make e2e-net-vde-922 SYSTEM=<disk>` | `run_net_vde_922` | Private VDE AppleTalk Echo before and after Finder Restart, then Shut Down. |
| `make e2e-audio-922`, `make e2e-sound-panel-922`, `make e2e-simpletext-922`, `make e2e-net-fetch-922` | `run_audio_922` / `run_apps_922` / `run_net_fetch_922` | Supported 9.2.2 (`v02.28`) checks for `[AUDIO-OUT]` completion, Sound Control Panel (`disk-apps-922`, which prefers `disk-ref-922`), SimpleText typing/save (`disk-apps-922`, which prefers `disk-ref-922`), and local-HTTP MacTCP/OT fetch + Quit (`#2087`, `#2139`). |
| `make e2e-sheepssl-922 [E2E_SHEEPSSL_ARGS="--browser ie5" \| "--bridge off"]` | `run_sheepssl_922` | Opt-in SheepSSL qualification (`#3757`) on a private `disk-apps-922` clone; needs an emulator configured `--with-sheepssl`. Pins `--sheepssl on\|off`, uses a per-run `NS_SHEEPSSL_DIR` (deleted afterwards), and checks that the account's real SheepSSL state is untouched. Bridge on: CA install through `http://10.0.2.2:4430/sheepssl-ca.crt`, plain-HTTP control, the required `test_anchors=loaded scope=.localhost` witness for this run's CA (`NS_SHEEPSSL_TEST_ANCHORS`), local `*.sheepssl.localhost` fixture arms on host port 443 as the primary verdict (positive, expired, wrong host, self-signed; tokens are the first path segment `/tok-<n>/` because the bridge logs only that), and optional public extras (example.com, badssl.com; `(info)`, failing the lane only on a security finding). `--simplify default|on|off` (#47): `default` (no pref, no env; the product default, on) and `on` (`NS_SHEEPSSL_SIMPLIFY=1`) add the simplified-page and View original arms; `off` passes the per-Mac pref key on the command line (`--sheepssl_simplify off`) and adds the unsimplified arm (no `html_simplify=` event). Bridge off: plain control and no bridge line for an `https://` attempt. Prints `SHEEPSSL-922-VERDICT:` and writes `result.json`; units in `tests/test_sheepssl_922.py`. |
| `make e2e-software-stage` | `run_software_stage` | Live software-staging gate: `sheep catalog resolve` -> `sheep stage` -> boot 9.2.2, insert staged image via `METHOD_OPTICAL_INSERT` RPC, open volume, launch the staged app in-guest. |
| `make e2e-uidump-live` / `make e2e-uidump-live-items` | `run_uidump_live_speedometer` / `run_uidump_live_items` | Live guest UI-introspection gates (Speedometer Quit dialog rect/title proof; Setup Assistant quit ParamText + hidden item check). |
| `make e2e-oldworld` | `run_smoke.py` (calls `scenario.run_lifecycle`) | The OldWorld/paravirtual lifecycle `make e2e` ran before 2026-10-17: ROM 1.1 + the read-only Mac OS 8.6 **ISO** (or `NS_E2E_MEDIUM=disk`) → clean shutdown via the **host→guest hook** → assert clean exit. No GUI driving. Softly deprecated OldWorld path; `tools/gates.sh full` still runs it for paravirtual-reachable changes. |
| `make test-vde-guest-recovery` | `vde_guest_ui` + real VDE peer | Activate Mac OS 8.6 Ethernet through the guest UI, prove AppleShare/NBP traffic before and after private-switch replacement, return a controlled frame through the guest-driver boundary, and compose the repeated-flap/reset ownership gate. Requires VDE and the qualified OldWorld fixture. |
| `make e2e-newworld [RUNS=N]` | `run_newworld` | Boot the resolved **Mac OS 9.2.2 ISO** (default profile `newworld-e2e-v0228`; pass `E2E_NEWWORLD_ARGS="--profile newworld-e2e"` for the 9.2.1 scene; `make e2e-newworld-jit-profile` adds `NS_JIT_PROFILE`) through the NewWorld slot/media path → require two settled, non-blank **Finder VNC frames** → authentic Cuda powerdown → clean exit + host/guest timing history/median. |
| `make e2e-ati-video [SYSTEM=disk.dsk]` | `run_ati_video` | Boot a **private writable copy of a 9.2.2 source disk through the product-default ATI Rage 128 path** (`newworld-ati-cursor-v0228` profile: the v02.28 ROM from 9.2.2 media, exact `ATY,Rage128Ps` identity, the guest-installed ATI NDRV, no host NDRV injection, 32-bit scanout, PM4 streams, hardware cursor, USB mouse) → sweep the VNC pointer across the screen → assert the exact identity and guest-driver boundary, that PM4 work launches, that the card model has zero GART failures/malformed packets/`tw` traps, and that the guest authors hardware-cursor positions. Cursor coverage remains a recorded measurement, not an assertion, while [#681](https://github.com/khawkins98/NewSheep/issues/681) is live. The supplied source is preserved; its private disk, wrapper output, and exact lease identity are retained in a printed `ati-video-media-*` directory. Input and evidence reads refuse a replaced lease. This remains a timeout-ended display diagnostic, not authentic guest-shutdown acceptance; an already-dirty source can still require Disk First Aid. The runner's `--profile newworld-ati-cursor` keeps the 9.0.1/v02.27 arm. ⚠ On 2026-10-17 both arms reached Finder on private copies of the default disk and failed only the malformed-PM4 check (v02.28 72, v02.27 62; n=1 each, [#2503](https://github.com/khawkins98/NewSheep/issues/2503)). |
| `make e2e-rage128ps-metal-aa`, then `make e2e-rage128ps-metal-ab BASELINE_SUMMARY=…` | `run_rage128ps_metal_ab` | Qualify the optional Metal resource cache behind the authentic Rage128Ps PM4 path. A/A first requires stable handled-draw time and authenticated ten-second changed-scanout cadence in the proven Deus Ex viewport under one whole-host lease. The same-binary cache-off/on treatment passes only when viewport cadence stays below 15% per-arm CV, all three pairs favor cache-on, and the median gain reaches the repository's 5% practical floor. Joined VNC receipts, lifecycle conservation, semantic viewport/final-frame controls, `NS_TIME_SCALE=1`, heartbeat-quiet provenance, conserved phase timing, and exact texture/depth scratch mechanism controls all fail closed. The bounded result is not the game's internal FPS or a general acceleration claim. |
| `make e2e-rage128ps-defer-aa`, then `make e2e-rage128ps-defer-ab BASELINE_SUMMARY=…` | `run_rage128ps_metal_ab --treatment defer` | Qualify the graduated owned/combined Metal queue and its explicit `0` rollback without accidentally disabling the treatment. Per-draw Metal timing remains explicitly off because that observer intentionally forces sequential submission. Instead, both arms require authenticated ten-second changed-scanout cadence; queue-off must report zero batch attempts and no defer census, while queue-on must conserve every queued draw, handle every batch with zero reject/CPU/ownership/capacity fallback, exercise a nonzero union subset, and match the terminal Metal compatibility census. A/A first calibrates the treated queue under one whole-host lease; A/B still requires unanimous pair direction and a 5% median cadence improvement. The result is bounded viewport presentation cadence, not engine FPS or general acceleration. |
| `make e2e-rage128ps-defer-busy-aa`, then `make e2e-rage128ps-defer-busy-ab BASELINE_SUMMARY=…` | `run_rage128ps_metal_ab --treatment defer --busy-host` | Exercise the same queue on a host that cannot become idle. This is a separate contended lane with a 30-second cadence window to reduce low-count quantization. Every child receives a continuous unrelated-CPU census, and each adjacent counterbalanced pair must have at least three samples per arm and median unrelated load within 25%. A competing emulator is accepted only when its exact PID set matches and sample occupancy differs by at most 10 percentage points across the pair. It retains the exact mechanism, lifecycle, stable A/A, unanimous direction, and 5% cadence gates. A passing result supports only a bounded improvement under measured comparable contention; it is not quiet-host or general-performance evidence. |
| `make e2e-rage128ps-async-busy-aa`, then `make e2e-rage128ps-async-busy-ab BASELINE_SUMMARY=…` | `run_rage128ps_metal_ab --treatment async --busy-host` | Qualify the default-off one-pending Metal submit/retire prototype while keeping resource cache and the combined queue enabled. Async-off must report no submissions; async-on must retire every submitted 64-command capacity batch, drain with zero pending work or fallback, and conserve queue ownership. The runner explicitly forces the separate `NS_M18_RAGE128PS_3D_ASYNC_CHAIN` prototype off and requires its zero-valued ledger, so an inherited developer setting cannot contaminate this one-batch comparison. The same authenticated lifecycle, semantic frame, A/A dispersion, adjacent-load balance, unanimous direction, and 5% cadence gates apply. One established NewWorld SIGSEGV may be retried at the same schedule position only before the viewport and only when every renderer ledger proves zero treatment work; the failed attempt remains in `attempts`. `NS_M18_RAGE128PS_3D_ASYNC_COMPARE=1` is a separate bounded observer that replays at most 16 retired batches synchronously into a submit-time private VRAM clone and compares the full aperture; the async guest result remains authoritative. Qualification forces it off because that replay intentionally perturbs cadence. A pass would support only bounded presentation benefit under comparable contention; a mechanism-valid but imbalanced or semantically incomplete batch remains inconclusive. |
| `make e2e-rage128ps-chain-busy-aa`, then `make e2e-rage128ps-chain-busy-ab BASELINE_SUMMARY=…` | `run_rage128ps_metal_ab --treatment chain --busy-host` | Qualify the separate default-off ordered-chain prototype with cache, combined queue, and async submission fixed on. A/A fixes chaining on in both labels; A/B alone varies `NS_M18_RAGE128PS_3D_ASYNC_CHAIN`. Chain-off requires exactly one batch per retired operation. Chain-on requires nonzero appends, a measured maximum between two and the hard cap of four, zero pending/fallback work, and exact `(submitted + appended) * 64` command conservation. The same semantic, pacing, load-balance, direction, and 5% gates apply. Before each adjacent pair, the runner requires a 20-second foreign-emulator-free epoch while explicitly permitting and measuring arbitrary ordinary CPU load; this avoids launching into a competitor already appearing or disappearing but does not prevent one from starting afterward or weaken the final exact PID/occupancy gate. Qualification closes Deus Ex only after the scored viewport window so the real launch-exit barrier drains terminal renderer work before shutdown. Once a completed pair irreversibly fails sampling, emulator-PID equality/occupancy, or the 25% load-delta limit, the runner emits a non-qualifying summary immediately; later boots cannot repair that pair. Qualified A/A `rage128ps-metal-chain-aa-20260813-000337` licensed same-binary A/B `rage128ps-metal-chain-ab-20260813-002405`, which produced non-unanimous direction and a -3.97% median cadence change. Automatic chaining is therefore NO-GO and remains default-off. |
| `make e2e-newworld-workload WORKLOAD=pinball-smoke` | `run_newworld_workload` | Boot the private **Mac OS 9.2.2** benchmark disk with the reusable apps HFS grafted → launch a real game → drive bounded gameplay → freeze a phase-local JIT profile → quit and power down authentically. |
| `.venv/bin/python run_audion_workload.py` | `run_audion_workload` | Reference `sse2e/app_runner.py` Mac OS 9.2.2 (`v02.28`) Panic Audion 3.0.2 MP3 encode & `[ALTIVEC-CENSUS]` workload (`--encoder default\|pmlame`, `--skip-opc4`, `--verify-playback` `[AUDIO-OUT]` check, read-only HFS+ `hfs_extract` + `afinfo`/`afconvert` WAV verification). Resolves `disk-ref-922` and `disc-audion-302` through `tools/assets.toml`. |
| `.venv/bin/python run_fractal_carbon_workload.py --shared-slot` | `run_fractal_carbon_workload` | Reference `sse2e/app_runner.py` Mac OS 9.2.2 (`v02.28`) **AltiVec Fractal Carbon 1.3 + CarbonLib 1.6** workload (`#3579`). Defaults to `disk-ref-922` (CarbonLib 1.6.0 already installed; skips offline upgrade when already at 1.6.0 and still upgrades older `disk-apps-922` clones), stages `altivecfractalcarbon.hqx` (`FractalCarbon`), drives UI via `RPC_METHOD_UI_SNAPSHOT` (`foreground-v1`, `census-v1`, `dialogText`), confirms title/About via Wave 2c region OCR (`OcrUnmeasured` -> `INCONCLUSIVE`), and verifies `[ALTIVEC-CENSUS]` & canvas SHA-256 across G4 NEON JIT, `--skip-opc4`, and `--cpu-model g3`. |
| `make e2e-newworld-photoshop` | `run_photoshop_smoke --coherent-vmon` | Supported `v02.28` Coherent VM-on lifecycle with native NVRAM on by default. The runner opens Photoshop, edits and discards a document, returns to Finder and requires authentic Shut Down on a private clone of `disk-ref-922` (`macos922-ref-20261229.dsk`) by default. See [the runner contract](#photoshop-coherent-vm-on) |
| `make e2e-newworld-photoshop-vmoff` | `run_photoshop_smoke` (`NS_E2E_PHOTOSHOP_VMON=0`) | The v02.28 VM-off first-launch arm, which was the default target before [#2319](https://github.com/khawkins98/NewSheep/issues/2319). ⚠ **Expected-failure registration remains pending legacy same-arm qualification ([#1898](https://github.com/khawkins98/NewSheep/issues/1898)).** The old unmerged [#1882](https://github.com/khawkins98/NewSheep/issues/1882)/[#1897](https://github.com/khawkins98/NewSheep/issues/1897) dependency framing is superseded: hybrid/split fixes landed, but product-profile results do not establish a passing first-launch witness on this exact v02.28 VM-off profile/Photoshop medium. A refreshed xfail decision requires resolved VM-state/profile provenance; genuine VM-on startup/Open was [#2404](https://github.com/khawkins98/NewSheep/issues/2404) and shutdown [#2082](https://github.com/khawkins98/NewSheep/issues/2082), both now closed (VM-on research is parked under [#1148](https://github.com/khawkins98/NewSheep/issues/1148)). The runner prints an `EXPECTED TO FAIL` banner before the run and an `xfail`/`UNEXPECTED PASS (xpass)`/`NO PREDICTION CHECKED` banner after it, and stamps `expected_failure` (tracker, blockers, since, outcome) into `result.json`; the measured `verdict` and exit code (FAIL=1, PASS=0, INCONCLUSIVE=4) are unchanged. Clean-disk preparation (`NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT`) never launches Photoshop and carries neither. Retire it by setting `EXPECTED_FAILURE = None` in the PR that meets [#1898](https://github.com/khawkins98/NewSheep/issues/1898)'s exit criteria. Clone the private installed **Photoshop 7.0.1 / Mac OS 9.2.2** disk → safely finish a completed post-crash Disk First Aid alert if present (bounded Return/Done retries tolerate delayed repair-time input polling) → drive first-launch dialogs over the explicit ADB mouse transport → require a live Photoshop UI → optionally create/fill/discard a document with `NS_E2E_PHOTOSHOP_USE=1` → quit to Finder → authentic shutdown. Set both `NS_E2E_PHOTOSHOP_USE=1 NS_E2E_PHOTOSHOP_FILTER=1` for the deterministic generated 4096x4096 TIFF (written to `/Users/Shared/NewSheep/Photoshop Bench/`; set `NS_E2E_PHOTOSHOP_FIXTURE=/abs/path.tif` to place it elsewhere) and **Filter > Sharpen > Unsharp Mask** workload. Before scoring, it explicitly sets Amount 50%, Radius 1.0 pixels, and Threshold 0, then OCR-validates all three fields; persisted Photoshop preferences cannot silently change the workload. It scores from confirming the filter through disappearance of Photoshop's real Progress window, validates a visible pixel change, discards the document, and regenerates the input before every run because Photoshop may update shared-file metadata. `NS_E2E_PHOTOSHOP_FILTER_HOST_SAMPLE_SECONDS=N` adds a native host sample stopped at that exact filter boundary; `NS_E2E_PHOTOSHOP_FILTER_PROFILE=1` instead records the exact phase's generated-block/guest-opcode topology in `jit-filter-phase-profile.json`. Both are attribution-only and their timings are not treatment scores. `NS_E2E_PHOTOSHOP_RELAUNCH=1` adds a same-boot second launch to its first non-modal UI and quits again; combine it with the ledger to archive `jit-phase-relaunch.json`. Host clipboard sharing is disabled so mutable host clipboard contents cannot add a launch alert. The result separates open-to-first-modal, dialog-to-ready, and total app-launch time and records phase-local/full-session cache flushes. `NS_E2E_PHOTOSHOP_LEDGER=1` records a low-overhead, exact open-to-first-modal ledger of wall time, emulator-thread CPU time, guest ticks, KCall slots, resume reconciliation, and ATA commands/sectors without generated-block counters. `NS_E2E_HOST_SAMPLE_SECONDS=N NS_E2E_HOST_SAMPLE_TO_FIRST_MODAL=1` gives the native sampler the same semantic stop boundary (the duration remains a fail-safe ceiling). Pair either launch sampling or exact filter sampling with `NS_E2E_JIT_NATIVE_MAP=1` to archive every generated native range and attribute anonymous MAP_JIT frames to guest block PCs without emitted hot-path counters; diagnostic mode retains unreachable generated bytes across metadata-only rollovers and fails closed if a real code-cache reset reuses addresses. `NS_E2E_PHOTOSHOP_PROFILE=1` enables the separate detailed launch profile; it is attribution-only and may be too intrusive to reach the UI. For such observer-heavy attribution only, `NS_E2E_PHOTOSHOP_LAUNCH_TIMEOUT=N` and `NS_E2E_PHOTOSHOP_FILTER_TIMEOUT=N` extend the corresponding semantic lifecycle waits while leaving their default 75 s and 60 s correctness bounds unchanged. ADB scopes out the separately retained default-USB absolute-VNC tracking defect. |
| `make e2e-newworld-photoshop-aa EXPERIMENT_ID=... RUNS=3` | `run_photoshop_ab` | Counterbalanced untreated Photoshop filter A/A. Both labeled arms carry the same reserved `__UNSET__` control, and launch provenance rejects the calibration variable if it reaches the emulator. Measured children also require launch-proven exact `NS_JIT_NO_HEARTBEAT=1`; ordinary smoke runs remain observable. The summary retains per-position variance/bias evidence but fixes timing, performance, and treatment claims false; only `baseline_qualification` can qualify. It uses the same machine-wide lease, private-media identity, filter semantics, and lifecycle gates as A/B. |
| `make e2e-newworld-photoshop-ab AB_ENV=... AB_A=... AB_B=... EXPERIMENT_ID=... RUNS=3` | `run_photoshop_ab` | Observer-free, same-binary counterbalanced filter A/B. It pins emulator revision/hash and clean source-disk hash, regenerates and validates the exact fixture, requires the visible filter result plus authentic shutdown, captures competing emulators before/at/after the scored interval, and retries only known pre-filter ACE/pre-Finder failures in place. The default three runs per arm produce `A,B,B,A,A,B`; sampled/profiled children are forcibly disabled. Direct runs also acquire the machine-wide lease by default, require a 20-second quiet window, hold it across the full batch, and persist the final CPU/emulator census as `host-exclusive.json`; contamination makes timing inconclusive and the command fail. Tune admission only with `NS_E2E_HOST_IDLE_SECONDS`, `NS_E2E_HOST_MAX_OTHER_CPU`, and `NS_E2E_HOST_EXCLUSIVE_WAIT`. A completed first session is not by itself a default-on graduation—reproduce any qualifying practical benefit in a second session. |
| `make e2e-newworld-appleworks` | `run_appleworks_smoke` | The Make target uses shared admission and automatic slot selection. The direct timing script and A/A and A/B targets retain exclusive admission. Not an expected failure since [#2058](https://github.com/khawkins98/NewSheep/issues/2058)'s residual FAIL was traced to the harness typing faster than the guest's 64-slot ADB key ring drains: the seed is typed at a human 80 ms/character, the runner arms `NS_ADB_KEY_TRACE=1`, and a nonzero `overflow=` (or `delivered` below `attempted`) in the exit-time `[ADB-KEY] summary` fails the run closed. It runs on `newworld-e2e-v0228` (Coherent Memory; the pre-[#3509](https://github.com/khawkins98/NewSheep/issues/3509) NK-window split overlay is retired). The recipe no longer auto-dismisses the extension-disabled VM alert; the reference source defaults to VM ON, so under the default VM policy ([#3451](https://github.com/khawkins98/NewSheep/issues/3451)) the guest starts VM; the A/A and A/B children pin `NS_M18_GUEST_VM_OFF=1` (hybrid, request declined) to stay comparable with their baselines. Clone `disk-ref-922` (`macos922-ref-20261229.dsk`) by default (override with `NS_E2E_APPLEWORKS_DISK`), wait out Finder's saved-window restoration, launch AppleWorks 6.2, build a deterministic word-processing document through guest clipboard operations, replace exactly 40,960 occurrences, OCR-prove the result, save it as `NSAWSmoke.cwk` through the Save dialog, Quit (no save-changes alert may appear), return to Finder, and shut down authentically. After shutdown the runner reads `/Desktop Folder/NSAWSmoke.cwk` from the stopped clone with the read-only HFS+ reader (`tools/ns_hfs_disk_receipt.py`) and requires the expanded text in it. The score begins only after the observed irreversible-action confirmation and ends at the first result-dialog framebuffer transition; OCR independently qualifies its semantics. Competing SheepShaver/QEMU processes make timing non-qualifying without invalidating lifecycle correctness. `NS_E2E_APPLEWORKS_PROFILE=1` records the exact phase's generated-block/guest-opcode topology; `NS_E2E_APPLEWORKS_HOST_SAMPLE_SECONDS=N` samples the validated emulator PID and stops at the same semantic boundary. Add `NS_E2E_JIT_NATIVE_MAP=1` to attribute anonymous generated-code frames with a generation-checked native map. All three are attribution-only and always disqualify timing as observer-intrusive. |
| `make e2e-newworld-appleworks-aa EXPERIMENT_ID=... RUNS=3` | `run_appleworks_ab` | Counterbalanced untreated Change All A/A using the same explicit unset-control, launch-proven heartbeat-quiet, and no-claim contract as Photoshop. It exists to recalibrate baseline variance under the exact A/B lifecycle and isolation shell, not to manufacture a treatment comparison. |
| `make e2e-newworld-appleworks-ab AB_ENV=... AB_A=... AB_B=... EXPERIMENT_ID=... RUNS=3` | `run_appleworks_ab` | Same-binary counterbalanced AppleWorks Change All A/B. It holds one machine-wide lease across the complete schedule, pins binary/revision/source media, forwards and verifies the named treatment, requires the exact OCR-qualified replacement result plus authentic shutdown, and rejects timing when the continuous lease census or any before/during/after snapshot finds another active emulator or sustained unrelated CPU load. The 5% per-arm CV gate follows the first qualified A/A calibration. Use the reserved value `__UNSET__` when an arm must test the true default; the launcher removes the named variable and provenance rejects any value for it. |
| `make e2e-newworld-persistence` | `run_newworld_persistence` | Derive one locked-boot + writable-data ATA artifact from the pinned ISO → modify a real SimpleText file in-guest → authentic shutdown → reboot the **same artifact** → reopen and verify the file while the source ISO remains byte-identical. |
| `make e2e-writable-volumes` | `run_writable_volumes` | Exercise runtime writable volume B through the coherence window and held-file refusal/release, then cycle that same persistent DQE four times while snapshotting per-cycle DQE/VCB, [#332](https://github.com/khawkins98/NewSheep/issues/332)-attempt, mount-state, modal, and File Manager liveness before cleanup. Only complete evidence with exactly ordered attempts 1/3, 2/3, 3/3 once each is `REPRODUCED`; all four clean cycles require complete positive controls, an in-place DQE, target VCB, and no modal for `NOT_REPRODUCED`. A no-medium contradiction, duplicate/extra/gapped attempts, or any dump/read/parse/ping/control loss is `INCONCLUSIVE`. QEMU lacks the host/RPC producer. |
| `.venv/bin/python run_writable_volumes.py --unit62-runtime` | `run_writable_volumes --unit62-runtime` | Narrow [#1650](https://github.com/khawkins98/NewSheep/issues/1650)/[#1012](https://github.com/khawkins98/NewSheep/issues/1012) discriminator: boot Unit-62 with no initial classic backend, retain ExtFS, then prove RPC attach/idempotent attach/detach/re-attach through unique runtime and original ExtFS DQE/VCB receipts. With `--unit62-runtime`, `--unit62-vmon-lane-zero` selects the committed `heavy-finder-v0227-vmon` configuration and its canonical Photoshop medium; it refuses `--system-disk` so a VM-on result cannot silently change media, and preserves that profile’s `nocdrom` prefs while appending only the required ExtFS root. `--unit62-runtime-control` retains the ExtFS probe but omits only the Unit-62 gate, `--unit62-reachability-only` stops at the Finder/Unit-62 seam, and `--unit62-data-aperture` is the R10-only coupled host-aperture/composite-write diagnostic. Its `ARMED` line is emitted at the first in-band aperture transaction, so the runner waits for Finder readiness before requiring it; a missing post-Finder line remains inconclusive. Every Unit62 arm explicitly enables UI-auth (no selector census since [#2249](https://github.com/khawkins98/NewSheep/issues/2249); the census would also arm a JIT chain break): an unavailable snapshot is unmeasured, not a zero. Failed-seam cleanup signals only the exact verified guest/wrapper lease and is bounded before the launcher fallback. These are separately registered bounded reachability checks, not Unit62 lifecycle/default-on evidence; normal C/T/C/T remains required. |
| `make e2e-newworld-native-install` | `run_native_atapi_install` | Boot the read-only **9.2.2 ISO as native ATAPI** with a separate raw 2 GiB ATA target → initialize it in Drive Setup → run the standard installer → remove the ISO → boot the installed target to Finder → authentic shutdown. For 9.2.2 the target boot goes through `sheep boot --system` (shared with `e2e-installed-target`) and fails when its `[VM-STATE]` receipts disagree with the published policy ([#3451](https://github.com/khawkins98/NewSheep/issues/3451)) or on the failed-VM alert ([#2642](https://github.com/khawkins98/NewSheep/issues/2642)). Default `--rom auto`: a 9.2.2 run uses the v02.28 ROM its media carries with a fresh private native NVRAM device shared by the installer and target boots; `--rom v02.27` or `NATIVE_NVRAM=off` keeps the earlier 9.0.1/v02.27 wire-off arm (see [the gate section](#native-newworld-iso-install-gate)). |
| `make e2e-hilite-persistence SYSTEM=<disk>` | `run_hilite_persistence` | [#2681](https://github.com/khawkins98/NewSheep/issues/2681) acceptance runner. Boot a private clone of an installed 9.2.2 disk through `sheep boot --system` (product profile, same-PID restart) with one private `HOME` shared by every launch; read `HiliteRGB` (UIDUMP `hiliteRGB`) and `$AF0` at each step; select Highlight Color entries in Appearance, converging on the popup's live selection and on `HiliteRGB`; then Finder Restart (in-process same-PID reset) and Shut Down plus a fresh launch, reading the colour after each. Default `--native-nvram on` (`NATIVE_NVRAM=on`, wrapped in a fresh private native NVRAM device via `sse2e.native_nvram`) requires `--store-witness "[NVRAM-NATIVE-WIRE] OWNER admitted"` (admission and same-PID restart retention) and a valid stopped Store by default. `NATIVE_NVRAM=off` (`--native-nvram off`) without `--negative-control` refuses fail-closed as `UNMEASURED` (exit 3); `NATIVE_NVRAM=off E2E_HILITE_ARGS="--negative-control"` expects the wire-OFF revert (`REVERTED`/`REVERTED`). Caller-owned trailing `-- --nvram-*` handoffs (used by `make e2e-nvram`) remain supported. `E2E_HILITE_ARGS` also carries `--colors`/`--persist-color` (indices, or names once labels are pinned), `--env K=V`, `--keep-work DIR`, and `--store-witness TOKEN`. On 9.2.2 the popup has no title, so it is found by position and driven by index; its names come from the popup inventory; each open popup is saved as a VNC frame for label review. Intentional black: `--colors ... Black` selects Other…, sets Value (HSV) or Lightness (HLS) to 0 in the Apple Color Picker, clicks OK and converges on `HiliteRGB` `000000000000` with the popup on Other…. Because the null-NVRAM lane also reads black, a black Restart/relaunch leg requires `--store-witness TOKEN` in that leg's own boot log (otherwise UNMEASURED). To retain `[NVRAM-ACCESS] FIRST bank=0 op=read` as the access witness, add `--env NS_NVRAM_NATIVE_WIRE_DIAG=1` on every launch. |
| `make e2e-siliconsheep-install` | `run_native_atapi_install --packaged` | Build the production SheepStation `.app` and prove the primary separate-device install, ISO-free boot, same-PID Restart, bounded whole-disk state-B mutation, managed state-A restore, and independent restored boot. `e2e-siliconsheep-native-install` is an alias. |
| `make e2e-siliconsheep-combined-compat` | `run_siliconsheep_install` | Retain the explicit legacy `combined.dsk` p6/p7 installation, partition-order switch, same-PID Restart, and Power Down compatibility contract. |
| `make e2e-siliconsheep-webview` | `run_siliconsheep_webview` | Build an isolated UI-test `.app`; click the real NewWorld wizard; install 9.2.2; reopen, configure, and start the VM through the WebView; then prove shared-folder bytes across same-PID Restart. |
| `make e2e-siliconsheep-import` | `run_siliconsheep_import` | Import a qualified writable 9.2.2 ATA/APM disk through the packaged product, prove the source unchanged and runtime ownership confined to the managed copy, then boot, same-PID Restart, and Power Down without optical media. |
| `make e2e-siliconsheep-optical` | `run_siliconsheep_optical` | Start an installed 9.2.2 packaged VM with an empty drive, insert and mount a real read-only ISO live, retain it across Power Down/start, then eject in Finder and reconcile the product state. |
| `make e2e-siliconsheep-shared-folder` | `run_siliconsheep_shared_folder` | Select an isolated host folder through the packaged product, open its file on guest `Unix`, Finder-duplicate/rename it, same-PID Restart, reopen it, Power Down, then compare exact bytes and Disconnect. |
| `make e2e-siliconsheep-exchange-disk` | `run_siliconsheep_exchange_disk` | Create the managed Exchange Disk, move a host file through its stopped-only product API, then prove Finder read/duplicate/eject, authentic Restart reinsertion and Power Down, exact export, and retained-byte reconnect. |
| `make e2e-siliconsheep-removable-import` | `run_siliconsheep_exchange_disk --attachment imported` | Import an external writable ATA/APM HFS image into VM ownership, keep its source byte-identical, then prove Finder read/duplicate/eject, authentic Restart reinsertion and Power Down, stopped-only exact readback, and retained-byte reconnect. This is removable ATA media, not USB, Zip, or floppy emulation. |
| `make e2e-webview-<phase>` (`ati-resize`, `standard-resize`, `ati-settings`, `host-3d-policy`, `install-completion`, `launch-recovery`, `shutdown-stall`, `console-*`) | `run_webview_variation` | Run one of the 12 focused packaged-WebView variations listed above against a generated UI fixture or disposable managed 9.2.2 import (`make e2e-webview-variations` lists them). |
| `make e2e-bench` | `run_benchmark` | Boot **Mac OS 9 + Speedometer** → drive the full suite over **VNC** → capture results → clean shutdown. |
| `make e2e-workload WL=<name>` | `run_workload` | Boot + attach apps disk → type-select **launch a real app** → **screenshot/pHash-gated** render-timing → quit → clean shutdown → per-workload perf row. (Fractal Carbon is entry #1.) |

On the VM-on Photoshop medium, the restoration wait requires post-READY FBC and
Finder Desktop observations followed by a fresh Finder `AppleWorks 6` window.
FBC can run before or after Finder restores that window; its ordering relative
to Desktop is not fixed. This log witness admits the following live UIDUMP,
rendered disk-label and File/Open checks, which still authorize the actual action.

The AppleWorks and Photoshop A/B entry points share `workload_ab.py` for treatment-input
validation, per-arm statistics, and machine-wide lease/evidence persistence. Their scored boundaries,
retry policies, media and binary provenance, semantic result checks, dispersion limits, and authentic
shutdown gates remain workload-specific. A new workload may reuse this orchestration layer, but must
still define and test its own complete acceptance contract; the shared wrapper never declares a
workload result valid. Each workload child owns a private process group, so cancelling a batch reaps
its boot-helper/emulator descendants before the machine-wide lease is released; SIGKILL is used only
if a bounded SIGTERM wait expires.

**Two sensors** for reading the guest — pick by app type:

| Sensor | Module | Use when |
|---|---|---|
| **Structured introspection** (windows/dialogs/controls/menus as objects, click by *name*) | `sse2e.uidump` (+ C++ Backend A) | dialog / standard apps (Speedometer, installers). |
| **Screenshot + perceptual hash** (menu-bar / render / convergence) | `sse2e.vnc.capture` + `sse2e.imagecmp` | **Carbon / fullscreen apps** — invisible to introspection (e.g. Fractal Carbon). |

> **Decision line:** dialog/standard app → introspection (`uidump.find_item`/`click_item`); Carbon/fullscreen
> app → screenshot (`run_workload`'s menu-bar/pHash gates). The hard-won reason: a Carbon app rendering
> fullscreen returns degenerate windows and its alerts emit no signal.

**The layers:** `run_*.py` entry scripts (`app_runner.py` / `journey.py`) → `sse2e` Layer 1–3 primitives.
Shared boot/drive/gate primitives live in `sse2e/drive.py`, `sse2e/session.py`, `sse2e/guards.py`,
`sse2e/driver.py`, `sse2e/menus.py`, `sse2e/finder.py`, `sse2e/file_dialog.py`, and `sse2e/app_ui.py`;
the guest-driving API an agent uses today is documented in [`AGENT-API.md`](AGENT-API.md), and the
`#3537` 4-layer `sse2e/` target architecture and module contracts live in [`ARCHITECTURE.md`](ARCHITECTURE.md).
For offline harness verification without building C++, run `tools/gates.sh e2e-offline` (runs doc gates + `make -C SheepShaver e2e-test`).

**Entry points** (not every script is a standing gate):

| Script | Target | Role |
|---|---|---|
| `run_smoke.py` | `make e2e-oldworld` | durable OldWorld/paravirtual gate (lifecycle) |
| `run_newworld.py` | `make e2e`, `make e2e-newworld` | durable 9.2.2 NewWorld visual lifecycle + timing gate |
| `run_newworld_workload.py` | `make e2e-newworld-workload` | private-asset NewWorld real-app feasibility/profile gate |
| `run_audion_workload.py` | — (CLI) | reference `sse2e/app_runner.py` Panic Audion 3.0.2 Classic MP3 encode, HFS+ extract, `afinfo`/`afconvert`, `[ALTIVEC-CENSUS]`, and optional `--verify-playback` workload (`#3536`/`#3574`/`#3579`; `Makefile` target deferred to Wave 3) |
| `run_fractal_carbon_workload.py` | — (CLI) | `sse2e/app_runner.py` AltiVec Fractal Carbon 1.3 + CarbonLib 1.6 + `RPC_METHOD_UI_SNAPSHOT` (`foreground-v1`/`census-v1`/`dialogText`) + Wave 2c region OCR + `[ALTIVEC-CENSUS]` workload (`#3579`; `--skip-opc4`, `--cpu-model g3`) |
| `inspect_ui.py` | — (CLI) | read-only live UI dump + annotated PNG window/item/`MenuBar` overlay via `NS_UI_DUMP_DIR` or `RPC_METHOD_UI_SNAPSHOT` (`#3551`) |
| `run_photoshop_smoke.py --coherent-vmon` | `make e2e-newworld-photoshop` | Private-asset Photoshop 7.0.1 lifecycle on `v02.28` Coherent VM-on. Shared boot admission and native NVRAM by default |
| `run_photoshop_smoke.py` | `make e2e-newworld-photoshop-vmoff` | v02.28 VM-off first-launch discriminator; expected-failure registration retained pending exact legacy profile/medium qualification ([#1898](https://github.com/khawkins98/NewSheep/issues/1898)); landed hybrid/split results do not qualify this arm |
| `run_photoshop_ab.py` | `make e2e-newworld-photoshop-ab` | private-asset, contention-qualified exact-filter A/B scheduler |
| `run_appleworks_install.py` | — | persistent private-asset AppleWorks 6.2 installer/launch verifier; intentionally modifies only the explicit `NS_E2E_APPLEWORKS_DISK` |
| `run_appleworks_smoke.py` | `make e2e-newworld-appleworks` | clone-only AppleWorks word-processing correctness/timing workload |
| `run_appleworks_ab.py` | `make e2e-newworld-appleworks-ab` | private-asset, contention-qualified Change All A/B scheduler |
| `run_newworld_persistence.py` | `make e2e-newworld-persistence` | durable writable-media save + same-artifact reboot gate |
| `run_native_atapi_install.py` | `make e2e-newworld-native-install` | durable native optical + separate target install/boot gate |
| `run_native_atapi_install.py --packaged` | `make e2e-siliconsheep-install` | primary packaged separate-device topology + validated target-role gate |
| `run_siliconsheep_install.py` | `make e2e-siliconsheep-combined-compat` | legacy combined-disk compatibility gate |
| `run_siliconsheep_webview.py` | `make e2e-siliconsheep-webview` | packaged first-user WebView + install + returning-use lifecycle gate |
| `run_siliconsheep_import.py` | `make e2e-siliconsheep-import` | packaged managed existing-system-disk import gate |
| `run_siliconsheep_optical.py` | `make e2e-siliconsheep-optical` | packaged runtime optical insert/persist/eject gate |
| `run_siliconsheep_shared_folder.py` | `make e2e-siliconsheep-shared-folder` | packaged direct-folder byte round trip across Restart gate |
| `run_benchmark.py` | `make e2e-bench` | durable gate (Speedometer perf) |
| `run_workload.py` | `make e2e-workload` | durable gate (real-app render) |
| `run_uidump_smoke.py` | — | introspection smoke / manual |
| `run_finder_open_smoke.py` | `make e2e-finder-open` | durable gate (Finder open-by-name converges; fails loudly on a missing item) |
| `run_mcp_live_922.py` | `make e2e-mcp-live SYSTEM=<disk>` | MCP server test: MCP acts, snapshots, boot log and the stopped disk judge; `E2E_MCP_ARGS="--drop <step>"` must fail |
| `run_fc_discover.py` | — | **one-off example** (discovery pattern) |
| `run_carbonlib_install.py` | — | **one-off example** (installer-driving) |

The ordinary install runner holds one shared boot-pool admission across installer and target
boots. Each launch owns its slot and VNC port, and the journey creates a private ATA disk,
UI directory and optional native NVRAM bundle. Direct CLI runs acquire admission themselves.
The Make target uses the same runner. Callers that already hold shared or exclusive boot
admission reuse it. In-process callers take admission before invoking the runner.

Copy-only campaigns, live calibration/inspection and explicit host sampling retain exclusive
admission and their machine-wide census receipt. The installer canary and the golden gate
also retain their own exclusive wrappers. Start an exclusive diagnostic with
`SheepShaver/tools/ns-host-lease exclusive` before acquiring any separate machine-wide lease.
Offline calibration of retained evidence takes no admission.

Packaged functional installs use shared admission. When reusing an existing VM, the installer
claims its canonical bundle and private writable disk through Restart, stopped inspection and
cleanup. A second installer targeting that bundle or referencing its disk through an alias is
refused before it changes VM state. The harness reads each boot log from its own live slot
lease. These claims coordinate the installer harness within the acceptance library.
See [#3280](https://github.com/khawkins98/NewSheep/issues/3280).

The 9.2.1 investigation modes in `run_native_atapi_install.py` are evidence-calibration and bounded
observation tools, not the packaged installation acceptance gate. Offline `--calibrate-*-receipt`
modes copy, fsync, and semantically recheck retained evidence without launching a guest.
`--inspect-installer-start-observer` admits the exact reviewed pre-Start, one-Start, copy-sheet, and
stage-transition bundles, delivers one Start, and then sends no further guest input. It may verify
only a continuous observed-copy prefix; terminal UI, stopped-catalog facts, and installation
completion remain separately classified. These modes require private writable target media and exact
run ownership under the slot protocol.

**Three perf-history reports (intentionally separate, not a shared primitive):** `bench_export` extracts +
parses Speedometer's in-guest **text report** (per-metric columns, CV% across runs); `workload` appends a
**render-time + result-pHash** row; `run_newworld` appends launch-to-Finder and shutdown timing with
guest `Ticks`/seconds kept separate from host elapsed time. Different shapes for different workloads;
all land under gitignored `artifacts/` history files.

The private Photoshop source can be normalized once after a crash with
`NS_E2E_PHOTOSHOP_DISK=/path/to/working-dirty-source.dsk NS_E2E_PHOTOSHOP_CLEAN_DISK_OUTPUT=/path/to/new-clean-master.dsk make e2e-newworld-photoshop-vmoff`
(the VM-off route; the VM-on census arm refuses clean-disk preparation).
That mode clones the source to the requested absent path, boots it directly, accepts only the
positively identified completed Disk First Aid result, and requires authentic shutdown. Ordinary
runs then clone the clean master. Installation and repair are never part of a scored app/filter
interval.

For a supported-profile filter diagnostic, explicitly select
`NS_E2E_CENSUS_PROFILE=newworld-native-product-v0228`,
`NS_E2E_PHOTOSHOP_VMON=0`, and
`NS_E2E_PHOTOSHOP_USE=1 NS_E2E_PHOTOSHOP_FILTER=1`. Set
`NS_E2E_PHOTOSHOP_SHARED_ROOT` to a new, absent canonical absolute directory and
`NS_E2E_PHOTOSHOP_FIXTURE` to its direct child `NewSheep Filter Bench.tif`.
The runner creates a private root and exposes only that generated TIFF through
normal `--extfs` arguments, then requires real mount, Unix-window and exact
document witnesses. The caption guard accepts only the exact basename or this
fixed workload's retained 6.25% RGB decoration. This explicitly shared arm does
not establish default-prefs parity or a different zoom mode. Omitting the option
preserves the old route; the 360-second cap and strict filter/quit/shutdown
judges remain unchanged. Normal cleanup still deletes the private guest clone.

Private VM-off navigation also requires qualified foreground snapshots before
Finder input. This explicitly executes guarded guest queries; it is functional
evidence, not a passive observer or a timing-equivalent comparison arm.

For initial private TIFF document and Unsharp Mask readiness, the UI must be
observed in Photoshop's qualified foreground context. Completed
`foreground-budget` refusals are unmeasured samples within the existing
30-second document or 20-second dialog deadline. They do not end that deadline
early. Each pending snapshot now receives the remaining original phase budget,
recomputed after its lease check, instead of the earlier per-request5-second cap.
This deliberately increases the individual request wait while preserving the
30-second document, 20-second dialog and360-second guest bounds. A host request
timeout is not a completed refusal and stops observation without sending a
replacement request. The runner retains the qualified
receipts and reports unavailable readiness as INCONCLUSIVE; this does not prove
that a document failed to open. Settings OCR and filter, pixel, quit and shutdown
checks remain separate acceptance requirements (tracker [#3074](https://github.com/khawkins98/NewSheep/issues/3074)).

The Unsharp Mask settings guard requires the measured 322x393 dialog content
layout, allowing translation within an unscaled screen. It parks the pointer
in that layout's observed neutral margin after field entry, so it cannot cover
Threshold's single digit. It still samples the blinking text caret over the existing
irregular eight-frame window, for at most three attempts. OCR uses an unresized,
lossless crop of that same frame's dialog with PSM11; all three parsed values
must match 50 / 1.0 / 0 in one crop. Full frames, crops and sample metadata are
retained. Missing or inconsistent screen, capture or pointer geometry refuses
measurement instead of guessing a crop or silently changing input mapping.

The private filter journey retains one qualified pre-context/frame pair within
the original 30-second document deadline. `06-filter-source.png` and its JSON
bind that original pair. A separate `06-baseline-post-authority.json` records a
fresh post-capture qualified observation, which authorizes subsequent input only
if the Photoshop PSN, exact fixture title/6.25% zoom, window identity, content
bounds and screen metadata agree, with an active document, clean AF0 and no modal.
The post observation shares the same absolute deadline, including persistence;
a newer refusal, unknown completion, changed context, lease loss or late result
cannot fall back to pre-capture authority. Sixteen was a previous observation
cap, never a minimum to fill or permission to extend readiness. Neither the pair
nor the post-context establishes faithful rendering: alternating white image
columns remain tracked in [#3081](https://github.com/khawkins98/NewSheep/issues/3081). Private
pixel differences are diagnostic only and cannot produce a passing pixel verdict.
The runner still executes strict settings, filter completion, discard, UI quit
and authentic shutdown. Completion requires a qualified document without an
Unsharp, Progress or other modal window within the original 60-second bound.
Discard requires a live save question naming the exact generated filename and
fresh qualified document absence within the original 20-second close bound.
After clean shutdown, decoded TIFF RGB must equal its pre-open fingerprint;
container metadata alone may differ. Only after these endpoints succeed does
the known rendering uncertainty produce INCONCLUSIVE (exit 4). Earlier failures
keep their own causes. UI quit does not establish a process-termination census,
and dialog completion does not establish the filter's mathematical correctness.

Photoshop smoke accepts `NS_E2E_WITNESS_ENVS` as an explicit JSON list of up to
three `NAME=VALUE` strings, separate from the one scored
`NS_E2E_TREATMENT_ENV` / `NS_E2E_TREATMENT_VALUE` overlay owned by SlotRunner.
The finite diagnostic set is `NS_M18_NK_WINDOW_GUARD`, `NS_EXIT_RAMDUMP`, and
`NS_M18_2337_SHUTDOWN_HISTORY`. For example, the list
`["NS_M18_NK_WINDOW_GUARD=1","NS_M18_2337_SHUTDOWN_HISTORY=1"]` requests two
witnesses. Omitted/empty input or `[]` requests none; inherited ambient witness
variables are not forwarded. Malformed lists, unknown/reserved names, empty or
whitespace/control-containing values, `__UNSET__`, duplicate names, and names
owned by the treatment or runner overlays refuse before media cloning or slot
launch. This is a forwarding interface, not a diagnostic or performance score.
`result.json` records `witnesses_requested` and, only after the lease-bound launch
record proves every witness and the treatment appear exactly as requested,
`witness_provenance.applied` plus the actual launch environment and profile.
Observer execution, emitted dumps, and guest lifecycle acceptance require their
own in-band evidence; forwarding alone establishes none of them. Nonempty lists
refuse in the A/A and A/B scheduler's internal heartbeat-quiet scored children,
preserving that scheduler's observer-free contract.

⚠ **Historical pre-`#3510` Routed Memory VM-shadow geometry note
([#2982](https://github.com/khawkins98/NewSheep/issues/2982)).** (`NS_ARCHITECTURE=routed` and
`[NW-VM-SHADOW]` publication were retired under `#2871 Phase C / #3509 / #3510`; under Coherent
Memory `boot.log` logs `[XLATE] VM-SHADOW DECLINED` instead. Retained pre-`#3510` logs on the
historical scope below behave as follows.) In a pre-`#3510` VM-on `boot.log`, check the
`[NW-VM-SHADOW] INSTALLED selector=56` line first. The guest chooses the shadow address, and any
change to memory layout before VMInit can move it in 4 KiB steps. Historical scope: v02.27,
Routed Memory, the Photoshop medium and one host, with runs from 2026-11-13/14 under the Epicycle
evidence root. In that scope the address predicted the outcome in all 41 scored runs:

- **`mode=subpage`** (for example `ea=00377000`): 20 of 20 runs failed, with `$AF0` going from
  `ffff` to `0003` (dsIllInstErr), once to `000c`, at about 30-60 s. Two more runs crashed in a
  temporary probe and are not scored.
- **16 KiB-aligned** (no `mode=subpage`, for example `ea=00378000 ... verified=1`): 21 of 21 runs
  had no `$AF0` error through their cap. None of them reached READY, including one that ran for
  30 minutes. The short aligned runs also executed about five times fewer blocks per second
  (about 1.0M/s against about 5M/s), so they may be stalled in a different way. Whether an aligned
  run reaches the Finder in a full-length lane is UNMEASURED here.

SUSPECTED: the subpage failure is the same class as the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) tail bomb. The A0 offset (tail start
+ `0x1e2`) and the `0x00040048` heap-link word match September's bomb; the fault offsets do not
(PC at tail + `0x3de` here, `0x101e` then).

Device-tree changes alone move the address. In this scope:

- The [#2623](https://github.com/khawkins98/NewSheep/issues/2623) edge-sensed ATA DMA interrupt cell moved it from `00378000` to `00377000`.
- An unused 256-byte property added with the level cell also gave `00377000` and failed (n=1).
- A 20 KiB property added with the edge cell gave `0037c000` with no error (n=2).

The padded runs used a temporary patched build that is not in the repository. Its patch,
`temp-diag-v2.patch`, is kept with the evidence. So a subpage failure says nothing about the most
recent commit. `NS_M18_ATAPI_DMA=0` removes the error code because it restores the aligned address;
it is not a demonstrated pass. Records: ledger `2982-EDGE-CELL-IS-THE-MECHANISM` and
[`I1151-TAIL-ROUTING-CAUSAL-TEST.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-TAIL-ROUTING-CAUSAL-TEST.md).

For AltiVec fallback attribution, set `NS_E2E_PHOTOSHOP_FILTER_BRIDGE_CENSUS=1`
alongside the VM-off Unsharp Mask workload. The lightweight JIT phase ledger
opens and closes the existing bridge counter at the filter boundaries.
`jit_phase_profile` in the workload result records the applied epochs. Use the
matching PID and epochs to read the `[WP3-BRIDGE]` and `[JIT-BRIDGE-FORMS]`
rows. The native filter sample can attribute host time independently. This
census covers inline JIT-to-interpreter callbacks and is disabled in timing A/B.

#### Photoshop Coherent VM-on

From the repository root, run `make -C SheepShaver e2e-newworld-photoshop`. The target
builds the emulator and native NVRAM creator and takes shared boot admission. The runner uses
`newworld-native-product-v0228`, pins guest VM on, and clones the unified installed
Mac OS 9.2.2 reference disk (`macos922-ref-20261229.dsk`) for each run.
`NS_E2E_PHOTOSHOP_ARTIFACT_DIR` can name a new directory under this checkout's
`SheepShaver/e2e/artifacts/` for the run's evidence.
`NATIVE_NVRAM=off` selects the same Coherent VM-on lifecycle with the NVRAM wire off.

The runner checks the live Coherent architecture, guest VM state, EDP activation, shadow
decline and clean sampled `DSErrCode`. It drives Finder to launch Photoshop, creates, fills
and discards a document, witnesses Finder return after Quit, and requires authentic guest
powerdown with exit 0. Native mode also requires an in-band NVRAM OWNER and a valid
stopped Store bank. The legacy Process Manager census is specific to the arm below.

#### Legacy v02.27 VM-on Photoshop

The direct runner's `NS_E2E_PHOTOSHOP_VMON=1` arm uses
`heavy-finder-v0227-vmon` (ROM 9.0.1 v02.27, guest-authored VM on) and only the canonical
`photoshop701-clean-benchmark-v2.dsk` Mac OS 9.2.2 source, copied privately for the run. It
adds `NS_M18_EDP_REDIRECT=1`, `NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR=1`,
`NS_JIT_ARENA_POSTPUBLISH=1`, and diagnostic `NS_IDLE_STAT=1` to report
completed guest idle-service checkpoints. UI-AUTH arms independently; the
selector census would insert a JIT chain break at FE06. It
does not arm the VM-off extension-dialog auto-OK. This VM-on arm omits the slot
`--exclusive` flag and requires an ancestor-owned outer `ns-boot-lock.sh shared` token; the
runner refuses before launch when that receipt is absent. Other arms retain slot exclusivity. The
preregistered functional bounds are a 3600 s slot and
1800 s for settled Finder, then up to 360 s for post-READY Finder startup:
the FBC-to-Finder handoff, restored AppleWorks window, fresh stable Desktop replies,
and a VNC/OCR witness that the `untitled` disk is drawn. The OCR uses the
enlarged label crop measured on this 640×480 Photoshop medium: W13's full-frame
OCR missed six visibly drawn labels, while the crop read all six and rejected
two blank pre-render frames. Other display sizes are refused as unmeasured.
The runner closes only
authenticated restored Finder documents. W14 showed that this medium can leave
`untitled` already selected after restoration; when File → Open is already
enabled, the runner checks the measured inverse disk-label pixels and skips
typing. Otherwise it confirms File → Open becomes enabled after type-to-select.
The observed Find by Content Indexing `Indexing Progress` dialog is waited out
without input inside the same startup deadline. Its application/menu and window
shape must match; other dialogs and guest errors still refuse startup. Waiting
does not establish Finder readiness or authorize dismissal.
The first admitted progress snapshot is retained as `00-vmon-startup-indexing.json`.
It sends the first disk Open shortcut once after a final fresh Finder receipt, then gives
that disk 60 s to open with two fresh guest replies. These checks address W12's
premature navigation while saved windows were still restoring ([#2259](https://github.com/khawkins98/NewSheep/issues/2259)). They are
specific to this Photoshop medium; an unobserved restoration sequence is a
readiness refusal, not a guest crash. Since [#2314](https://github.com/khawkins98/NewSheep/issues/2314) (PR [#2315](https://github.com/khawkins98/NewSheep/issues/2315)) such a timeout, and the desktop-stabilization
timeout, score **INCONCLUSIVE (exit 4)** with `result.readiness_timeout` naming the bound,
unless a post-READY `$AF0` error was seen, which stays FAIL. If that one disk Open does not authenticate
within 60 s, `00-vmon-disk-open-timeout.json` retains the last fresh UIDUMP reply
and `00-vmon-disk-open-timeout.png` retains a terminal VNC frame. They are taken
in sequence, so they do not prove one atomic guest state or that the shortcut
was consumed. W18 lacked these terminal receipts and could not classify its
selected-Open timeout further. Set `NS_E2E_PHOTOSHOP_LAUNCH_TIMEOUT=N` before a
registered diagnostic arm for the separately bounded Photoshop **first-modal**
wait (W17 used 900 s; W18 registered 1200 s). The following dialog-clear sequence remains bounded
at 60 s. These longer bounds accommodate VM-on Finder and app
startup; they are not timing qualification. `result.json` retains the profile, source hash,
private medium, launch environment, guest shadow publication and bounds. Its
`photoshop_first_ui` receipt records the first in-band Photoshop modal even if a later step
fails. Only the completed Quit and authentic shutdown produce lifecycle `PASS`. The v02.28
VM-off arm (`make e2e-newworld-photoshop-vmoff`) keeps its 360 s slot, 240 s Finder, 75 s
launch-dialog wait and VM-off auto-OK. The [#1898](https://github.com/khawkins98/NewSheep/issues/1898) expected-failure banner applies only to that
`-vmoff` arm.

During the VM-on first-modal wait, `02-first-modal-evidence.json` records
periodic VNC frames, a final frame on timeout, and one nonce-bound UIDUMP request
at a time. A completed reply is archived only when both the done file and payload
carry the request nonce. `UI_REQUEST_UNSERVICED` means the guest did not answer
that request within the observed window; UIDUMP and `[APP]` share the guest idle
service, so this alone does not prove Photoshop is hung. The `[APP]` Photoshop
modal event remains the first-UI acceptance witness. Screenshots and UIDUMP
replies are diagnostic, and a timeout without a final frame leaves the terminal
screen unmeasured.

Without the process census (that is, invoking the runner directly with only `NS_E2E_PHOTOSHOP_VMON=1`), the VM-on Quit phase is **observation-only**. It saves `05-quit-before.png`,
submits one Cmd-Q, and observes for 120 s without further keyboard input. The
action's monotonic and wall-clock submission times, transport return, periodic
frames, final `05-quit-final.png`, APP events and nonce-paired UIDUMP replies are
retained in `05-quit-evidence.json` and `result.photoshop_quit_evidence`.
Screenshots use the same 30 s cadence and 64-periodic-frame cap as launch;
only one UI request can remain pending. A transport return does not establish
that the guest consumed Quit, and a save/confirmation dialog is retained without
answering it automatically.

W16 showed Photoshop's visible UI beside an inactive Finder UIDUMP context.
`CurApName`/APP and a process's WindowList do not identify process termination;
even a fresh Finder UI cannot prove that Photoshop is no longer running in the
background. Without the census opt-in below, this VM-on phase ends with
`quit_completion=UNMEASURED`, overall
`verdict=INCONCLUSIVE` (exit 4), and `shutdown=NOT_ATTEMPTED`. It cannot produce a
lifecycle PASS or proceed to relaunch/shutdown. A missing UI reply, one Finder
APP event, or four non-Photoshop events cannot change that verdict. This legacy
observation path is covered by host tests;
guest Quit behavior remains **UNMEASURED** until a retained run supplies evidence.

#### Legacy Process Manager exit witness

The direct `v02.27` recipe below selects the census used in [#2319](https://github.com/khawkins98/NewSheep/issues/2319). W30 and W31 on [#2043](https://github.com/khawkins98/NewSheep/issues/2043)
recorded passing lifecycle runs, and [#2319](https://github.com/khawkins98/NewSheep/issues/2319) recorded 4/4 successful launches and census-witnessed Quits.

`NS_E2E_PHOTOSHOP_PROCESS_CENSUS=1` additionally opts the VM-on arm into the
`census-v1` guest-owned full provider from draft [#2263](https://github.com/khawkins98/NewSheep/pull/2263).
The runner sets and checks exactly one each of `NS_UI_PROCESS_CENSUS=1` and
`NS_UI_PROCESS_CENSUS_GUEST_FULL=1` in launch provenance. A binary without the
full provider fails closed. VM-off and ordinary UIDUMP requests retain their
behavior. [W29](https://github.com/khawkins98/NewSheep/issues/2043#issuecomment-5925827180)
verified one full early-READY guest-owned census on this ROM/VM/medium; it did
not run the Photoshop lifecycle. For a new measurement, record the exact
source, binary and lease identity for the run.

The acceptance sequence is:

1. After Finder READY and the existing restored/actionable desktop checks,
   before the first disk selection/Open input, request a first safety census
   with its own 240 s bound. Restored-window cleanup belongs to the existing
   readiness phase. The census must enumerate Finder as the front process,
   and Photoshop must not already be running. `current` is recorded but not
   required: the query runs in the idle service, so a background app such as
   Control Strip Extension can be current while Finder is front (W30). Missing service
   leaves `live_trap_return=UNMEASURED`; a valid reply records only that this
   particular call sequence returned on this arm. Later caller contexts remain
   separate live trials.
2. Before Cmd-Q, request a complete census with a 240 s bound. Bind the unique
   `Adobe Photoshop 7.0` process and executable name, APPL type, creator signature,
   PSN, launch date and FSSpec (volume, parent ID, raw filename). Require Photoshop
   front and the exact Finder identity retained from the safety census. Unsafe or
   missing evidence stops here without sending Quit.
3. Submit the existing single Cmd-Q. During a census-only 600 s passive wait,
   require two fresh complete censuses with distinct nonces and advancing
   sequence/guest ticks. Both must omit the bound Photoshop PSN and any matching
   executable/name/signature, retain the same Finder, and identify Finder front.
   A replacement application or reused PSN is refused. If the original Photoshop
   remains, keep waiting and reset the consecutive-absence count; never send
   another key or confirm a dialog.

Every accepted census must independently show a bounded complete enumeration:
at most 64 unique canonical PSNs, successful current/front controls present in
the list, one successful info query per process, and the final GetNextProcess
`-600`/nil terminator. The same nonce must match request, done, UI payload and
census. Each reply must contain the full guest-owned 240-byte Ptr receipt:
successful allocation, valid span and guards, the exact query/export counts,
successful disposal, and clear guest `$AF0` both before and after the queries.
The outer UI sample must also have readable `$AF0=0000` and non-modal metadata.
The UIDUMP/UI-error sample and process calls are sequential, **not atomic**;
these controls cannot prove no transient error or focus change occurred between
samples. TickCount wrap is supported, but unchanged or regressing ticks between
censuses cannot prove liveness.

W29's single full query took about 126 s from READY to reply. The old 60 s
pre-query and 120 s two-query bounds would have censored that observed pace.
The longer census-only bounds remain within the existing 3,600 s functional
lifecycle slot; they are prospective functional limits, not timing evidence.
Ordinary VM-on retains its 120 s Quit observation.

Only a validated pair permits `quit_completion=PROCESS_EXIT_WITNESSED` and
proceeding to the separately scored authentic-shutdown gate. The transport action's
`guest_consumption` remains UNMEASURED: process absence does not prove which input
caused it. All missing, partial, malformed, stale or unsafe replies yield overall
INCONCLUSIVE (exit 4), with shutdown NOT_ATTEMPTED. The census arm refuses the
clean-disk preparation and relaunch variations, whose lifecycle contracts differ.

`00-process-safety-*`, `05-process-pre-*` and `05-quit-*` archive requests,
nonce-bound payload/done pairs, validation decisions, periodic frames and final
frames. Only one census request remains pending at a time; timeout does not replace
it. Publication and reads are bracketed by live slot-lease verification; the run
identity is retained in `ui/slot-identity.json`. If the nested guest call never
returns, the host wait can expire but cannot unwind that guest call. Preserve the
provider's BEGIN/CALL/RETURN/END log and report that arm as UNMEASURED.

Run the outcome-only census arm from the repository root with an already built, identified emulator
binary and a private slot that no other run owns. Set the binary and artifact paths
to the campaign's actual inputs.

```sh
NS_SLOT_BINARY=/absolute/path/to/SheepShaver NS_E2E_PHOTOSHOP_ARTIFACT_DIR="$PWD/SheepShaver/e2e/artifacts/vmon-attempt" \
NS_E2E_PHOTOSHOP_VMON=1 NS_E2E_PHOTOSHOP_LAUNCH_TIMEOUT=1200 \
NS_E2E_PHOTOSHOP_PROCESS_CENSUS=1 \
NS_E2E_TREATMENT_ENV=NS_M18_2043_NARROW_DR1_ROUTE NS_E2E_TREATMENT_VALUE=1 \
NS_E2E_SLOT=2 SheepShaver/tools/ns-boot-lock.sh shared --purpose "Photoshop VM-on outcome" -- \
SheepShaver/e2e/.venv/bin/python SheepShaver/e2e/run_photoshop_smoke.py
```

Choose an unowned slot in `0..15`; `16` is invalid. The shared boot admission does not
reserve a particular slot, so inspect its live lease before launch. The artifact
directory must be a new path **inside this checkout's** `SheepShaver/e2e/artifacts/`;
an external path is refused before boot.

Storage attribution is default-off and never changes guest requests:

- `NS_E2E_STORAGE_IO_PROFILE=1` forwards host-call counts, bytes, request shape, and monotonic
  backend time to repair and every packaged-install emulator. `NS_E2E_REPAIR_PHASE_LEDGER=1`
  additionally brackets the first positively identified Disk First Aid UI through settled Finder,
  freezes JIT/platform work at those guest-observer boundaries, requires complete classic `.Disk`
  backend coverage, writes `repair-phase-attribution.json` in the slot run, and finishes by authentic
  guest shutdown. Mac OS 8.6's routine check self-closes without a separate completion event, so the
  artifact deliberately names the broader repair-to-Finder interval; it must not be cited as pure
  repair time. `NS_E2E_REPAIR_SINGLE_ARM=1` skips the repair negative control and therefore exits
  4/INCONCLUSIVE: one attribution observation is not a performance treatment comparison. Add
  `NS_E2E_REPAIR_HOST_SAMPLE_SECONDS=1..600` to sample the exact emulator PID from the first
  harness observation after phase start through settled Finder. The value is a ceiling and the
  boundary-stopped sample is attribution-only. This lane overrides the boot profile's heavyweight
  `NS_JIT_TRACE_RING` observer so trace recording cannot become the measured repair owner.
- `run_native_atapi_install.py --packaged --copy-phase-only` brackets the real Start/Quit states,
  then requires authentic stop, target-layout inspection, and unchanged source ISO. It writes
  `artifacts/installer-copy-phase.json`; every single run explicitly denies a timing claim.
  For the [#3242](https://github.com/khawkins98/NewSheep/issues/3242) ring-only comparison, use explicit `--ata-access-ring on` (256 entries) and
  `--ata-access-ring off` (0). Both retain TERM and exit-RAM evidence. Omitting the option
  keeps the ordinary packaged default. The `ataAccessRing` field in `installer-run-evidence.json`
  matches the live supervisor lease to its exit snapshot and checks the emulator's taskfile
  callback configuration and the completed exit drain. The on arm
  also requires a nonempty access-PC ring dump. A missing or conflicting receipt makes the
  explicit arm UNMEASURED.
  Compare copy windows from the same fresh binary, using ATAPI DMA and private clones of the
  same stopped 2 GiB `--packaged-seed` with universal 9.2.2, v02.28, Coherent Memory, guest VM off
  and 256 MiB. Measure fresh control spread, then alternate arms and compare retired host
  instructions per target sector written. Require equal target writes and source ATAPI blocks
  read, live JIT fast path, authentic copy completion and shutdown, and record any recovery.
  The 2026-11-26 trial at `9fca74c14` verified both ring settings in the live packaged
  emulator across 13 completed copies and authentic shutdowns. Two of three control
  positions qualified, and none of the four attempted pairs matched both guest-work counts.
  The packaged effect is UNMEASURED and the 256-entry default remains on. A separate
  synthetic PIO comparison measured about 197 additional retired instructions per taskfile
  callback with the ring on. Its memory-backed workload establishes the callback cost.
  [Attempt counts, method and limits](https://github.com/khawkins98/NewSheep/issues/3242#issuecomment-7186607239)
- `NS_E2E_INSTALL_PHASE_LEDGER=1` freezes aggregate JIT/device work at those boundaries and
  automatically arms the storage syscall observer for the same interval. Its platform JSON covers
  ATA, shared/standalone ATAPI, and every open NewWorld file backend with qualified monotonic
  deltas. The installer also writes an `attribution` object: emulator-thread CPU and synchronous
  storage syscall elapsed time are explicitly overlapping observations, while guest execution,
  JIT, emulated-device, and idle/wait residuals remain `UNKNOWN`. Do not add or subtract these
  clocks as if they formed an exclusive wall-time partition.
  The frozen JIT JSON's additive `jitWork.chainSitePool` object records the active limit,
  process-cumulative high-water and dropped-site values at Start and Stop, plus their interval
  changes. A positive `droppedDuringPhase` proves translation attempted to register direct-chain
  sites after the pool filled during that interval. It does not count executed dispatcher trips or
  establish a throughput cost. `highWaterIncrease=0` can coexist with phase-local drops when the
  process reached its high-water before Start. These boundary reads add no hot-path counting.
  Add `NS_E2E_INSTALL_JIT_PROFILE=1` for an intrusive phase-local generated-block/fallback
  profile at the same boundary; its duration is attribution-only and cannot score a treatment.
  `NS_E2E_INSTALL_INVALIDATION_SHADOW=1` compares exhaustive expected invalidation identities with
  identities touched by production mode 2; its restored exhaustive cost invalidates timing.
- `NS_E2E_INSTALL_ATI_PM4_OVERRUN_MAP=1` forwards the default-off `NS_ATI_PM4_OVERRUN_MAP=1`
  ([#2509](https://github.com/khawkins98/NewSheep/issues/2509)) to each packaged install-stage launch, for the [#2513](https://github.com/khawkins98/NewSheep/issues/2513) gap-1 check. An ambient
  `NS_ATI_PM4_OVERRUN_MAP` is not added to the overlays; only exact `1` arms this overlay. It needs
  the product profile's bound PM4 observer; check `[ATI-PM4-OVERRUN] armed` in each boot log.
- `NS_E2E_INSTALL_JIT_FATAL_MAP=1` forwards the default-off `NS_JIT_FATAL_MAP=1` crash receipt
  to each packaged installer emulator launch. A fatal JIT signal then records the owning
  compile-time PPC word and native interval, subject to the 64 MiB sidecar cap. The receipt
  identifies translation ownership, not the source of an invalid guest address; an ordinary
  launch without this selector does not retain the map.
- `NS_E2E_INSTALL_JIT_GAP_TARGET_ONCE=1` forwards the default-off
  `NS_JIT_GAP_TARGET_ONCE=1` into every packaged emulator launch. It prints the
  first taken `bclr`/`bcctr` transfer into `[0x51000000,0x68000000)` with the
  source PC/opcode, pre-link LR, post-decrement CTR, target and execution lane.
  Ambient `NS_JIT_GAP_TARGET_ONCE` is ignored; only exact `1` arms this overlay.
  This bounds the immediate branch before a VM-off wild-fetch slide, not the
  writer of LR or a guest/JIT root cause. A run without `OBSERVED` still needs
  separate proof that the relevant branch executed.
- `NS_E2E_INSTALL_JIT_POINTER_CHASE_ONCE=1` forwards the default-off
  `NS_JIT_POINTER_CHASE_ONCE=1` and `NS_TERM_DUMP=1` into each packaged guest.
  The latter preserves a terminal summary if copy times out and cleanup sends
  SIGTERM. The probe matches the exact
  relocated PPC loop `818c0000,892c0004,712900ef,4082fff4` and records the
  native `lwz r12,0(r12)` source address, raw RAM cell bytes when safely backed,
  the post-byte-swap result and cached `r12`, plus `r3`, LR and sample ordinal, at
  the first loaded pointer whose wrapped `+4` byte lies outside RAM.
  A `FIRST-EXEC` line proves this matched block actually ran. Native valid-hop
  range checks skip the C helper after that first sample. On an invalid result,
  it prints up to 16 sampled rows and the first sampled byte/result mismatch.
  Rows are sparse and may span calls; `r3`/LR identify their context. Native
  hop count and intervening byte/result mismatches are unmeasured.
  A match count other than one makes function identity inconclusive. The probe
  changes the armed block's timing; it does not prove the earlier pointer writer,
  a JIT defect, copy completion or a shared cause with another fault.
- To retain the last 16 entries to one relocated PPC JIT block before a fatal JIT fault, set all
  three explicit selectors: `NS_E2E_INSTALL_JIT_TARGET_WORDS_SIGNATURE` to 9–16 verified
  comma-separated PPC words (`0x` plus eight hex digits each),
  `NS_E2E_INSTALL_JIT_TARGET_WORDS_QUIET=1`, and
  `NS_E2E_INSTALL_JIT_TARGET_WORDS_ENTRY_RING=1`. The packaged runner forwards only this
  complete arm as `NS_JIT_TARGET_WORDS`, `NS_JIT_TARGET_WORDS_FOLLOW=0`,
  `NS_JIT_TARGET_WORDS_QUIET=1`, and `NS_JIT_TARGET_WORDS_ENTRY_RING=1` on each emulator
  launch. Missing or malformed selectors are refused; ambient emulator flags are ignored.
  Check the signature against the guest's actual instruction words before launching. A
  unique-observed signature and retained entry can show `r3` and LR before that block's
  body, but cannot identify the earlier producer or prove JIT correctness. In the [#2107](https://github.com/khawkins98/NewSheep/issues/2107)
  retained fault path the match begins at `0x004a6a44`, while the function starts at
  `0x004a6a30`; the intervening `cmpwi r3,0; bne` does not write r3. Treat the block
  pre-body value as function input only if those preceding bytes recur. The fatal
  receipt reports multiple matches and overwritten ring history explicitly. It
  also prints on a classified interpreter guest-fetch fatal; those rows are
  historical and do not identify the wild-fetch producer or establish adjacency.
- For the [#2107](https://github.com/khawkins98/NewSheep/issues/2107) end-of-copy operand arm, set
  `NS_E2E_INSTALL_JIT_INTERP_RANGE=0044de10-0044de48` and
  `NS_E2E_INSTALL_DECODE_TRACE_PC=0044de3c` together. These exact selectors forward
  `NS_JIT_INTERP_RANGE=0044de10-0044de48` and
  `NS_M18_DECODE_TRACE=0x0044de3c:r7,r10,r9` to each packaged emulator launch; other
  values are refused. The JIT range tests the **block leader** (`0044de10` in the retained
  fatal receipt), not the interior load PC. A result needs an exact `0044de3c`
  `decode-pre-handler` hit in the relevant copy window; a JIT containment hit or silence
  does not supply pre-instruction operands. Forcing this block through the interpreter can
  change timing or guest behavior. The trace identifies operands if reached and does not
  establish a JIT bug, guest pointer producer, or root cause.
- `NS_E2E_INSTALL_HOST_SAMPLE_SECONDS=1..600` samples the exact emulator PID. The value is a
  collection ceiling; a faster install stops the sample at the semantic Quit boundary.
  `NS_E2E_INSTALL_JIT_NATIVE_MAP=1` additionally maps generated frames and is accepted only in the
  copy-only lane, where no later relaunch can overwrite its cache generation.

Keep treatment selectors explicit in the boot record. Correctness PASS, a mechanism ledger, or an
observer-bearing duration is not a performance verdict.

### NewWorld visual lifecycle gate

Run `make e2e-newworld` from `SheepShaver/`. It resolves `iso-921`, uses `sheep boot --media`
to wrap the ISO's bootable HFS partition in a transient locked ATA image, and launches the committed
`newworld-e2e` profile through `ss-slot-boot.sh`. The source ISO is never modified.

`[SYSV]` and `[READY]` are necessary but not sufficient: after Finder settles, the gate requires a
live per-slot VNC listener, captures two frames one second apart, rejects black/uniform output, and
requires the masked pHash distance to stay within 12. It then signals the exact lease PID with
SIGUSR1 and requires the authentic Cuda POWERDOWN, `[DUMP-DONE]`, wrapper exit 0, and
`BOOT-VERDICT: PASS`. Outcomes use Truth Protocol exit codes: PASS=0, FAIL=3, INCONCLUSIVE=4.

Each run writes `artifacts/newworld-<timestamp>/timing.json`, the two PNGs, and copies of the slot
`boot.log`, prefs, launch record, and `baseline-manifest.json`. The baseline manifest is the
full-SHA-256 [#381](https://github.com/khawkins98/NewSheep/issues/381) evidence for the committed profile, ROM, source ISO, executable, host, source revision,
expected devices, and transient locked-media policy; it contains no absolute asset paths. The
contract pins the known passing ROM and ISO hashes, so another same-sized image cannot silently
define a different baseline. The exact resolved emulator binary is both hashed and pinned into
the child environment; unapproved ambient `NS_*` controls and a dirty source tree (untracked files included; see
[Troubleshooting](#troubleshooting)) make the run INCONCLUSIVE. Repeat children re-measure the full launch identity before accepting their shared
batch manifest. Host fields (`launch_to_ready`, shutdown, total) are never conflated with the guest's `[READY]`
ticks/seconds. Every profile also prints `[READY-WALL] process_wall=<s>s at READY` directly after
`[READY]`: host monotonic seconds since the emulator process started, because `[READY]`'s own
seconds are Ticks/60 and are wall time only when the guest tick runs at 60 Hz. It excludes launcher
time before the process existed, and no harness verdict reads it yet. Each run also exports a paired >=10-second `guest_clock` interval from host monotonic
time, low-memory Ticks, and DEC, requires an explicit `CONFIG-FP timescale=1`, a 60.15 +/- 1.0 Hz
interval rate, and per-sample cadence within +/- 5.0 Hz,
and verifies both NewWorld host-writer counters remain frozen while the authentic ROM counter accounts
for Ticks after ownership. An absent, short, or out-of-tolerance interval fails
the lifecycle; fast boots wait boundedly for the real ten-second interval before requesting shutdown.
Passing runs also append
`artifacts/newworld-history.csv` and print the launch-to-ready delta from the prior run.

`make e2e-sdl2-finder` is the backend-specific presentation qualification. It starts by
clean-configuring `--with-sdl2`, records the configure command and complete build log, hashes the
resulting executable, and passes that exact binary to this lifecycle with
`--qualify-finder-presentation`. In addition to the normal nonblank/stability checks, each retained
frame must be exactly 640x480 PNG/RGB8 and remain within a position-sensitive 16-pixel-cell
color signature, an 8-pixel native-gradient signature, and a native-position signed horizontal/
vertical gradient comparison of the fixed `newworld-e2e` Finder scene.
The qualifier now waits for two consecutive qualifying frames, one second apart,
within the existing boot timeout (including the wait for READY). READY alone
does not establish that Finder's windows and icons have finished drawing.
Every attempt is retained as `finder-readiness-NNN.png`, with scores in
`timing.json`; only the accepted pair is copied to `01-finder.png` and
`02-finder-stable.png`. No thresholds or wrapper/shutdown timeouts are changed.
`--wait-finder-scene` applies the same bounded pixel-readiness rule to an SDL3
control without demanding SDL2's dirty-producer witness. The SDL2 qualifier
still requires that witness. Both options are functional-only and reject
timing/observer campaigns; ordinary lifecycle captures remain unchanged.
Only the changing clock/application-label menu
corner is masked; no body pixels are excluded. Deterministic within-region 8--128-pixel tile
shuffles, exact within-cell pixel shuffling, within-cell 4x4-block permutations, 8x8-cell rotations,
16-row band shear, and 250x160 or larger black window occlusions fail, while independent retained
clean frames and a benign +/-7 checker pass. The compact
qualifying/rejected samples, an independent exact-tip calibration, and hash-linked bounded raw
build/timing/lifecycle evidence live in `e2e/testdata/finder-presentation/`, so a fresh worktree can
audit the oracle provenance. Each run stores its color, edge-energy, and signed-detail errors and thresholds in
`timing.json`. This
qualifies only the measured
640x480x32 `newworld-e2e` arrangement; other formats, wallpapers, window arrangements, and live
mode-switch stress remain unmeasured, as does SDL3 staging and snapshot parity. Set
`NS_SDL2_FINDER_ARTIFACT_DIR` to choose the receipt directory and pass lifecycle overrides through
`E2E_SDL2_FINDER_ARGS`.

For serialized **functional** acceptance, pass
`E2E_SDL2_FINDER_ARGS=--slot-exclusive`. This preserves slot ownership without
enabling the optional `--host-exclusive` benchmark CPU-idle requirement. The
outer caller still owns the mkdir boot lock and canonical loadgate; take the
load sample after the wrapper's build, or invoke the lifecycle runner directly
against a separately recorded fresh build. These results establish functional
acceptance only, not performance. See `tools/README-slots.md` for the distinction.

The receipt marks the SDL3 host-window mouse capture/release RPC as `UNMEASURED`: [#1040](https://github.com/khawkins98/NewSheep/issues/1040) qualifies
pixels and lifecycle, not input capture, and SDL2 does not share that host-window path. The ordinary
`make e2e-newworld` gate continues to require both RPC transitions.

The SDL2 native NewWorld path reaches its dirty-surface producer without calling `VideoVBL`, so its
presenter was never invoked and the former presenter-only VNC update could not even create the lazy
listener. SDL2 now mirrors each producer-authored dirty rectangle directly to VNC and records the
first positive rectangle census in the receipt; the later presenter no longer duplicates delivery.
When `vncserver=false` the new branch is skipped completely. This bounded repair also unblocks the
SDL2 audio acceptance in [#1041](https://github.com/khawkins98/NewSheep/issues/1041), whose guest workload needs VNC control, but it does not qualify audio.

**9.2.2 audio-out lane ([#2087](https://github.com/khawkins98/NewSheep/issues/2087)).** `make e2e-audio-922` runs `run_audio_922.py`, which wraps one
`run_newworld.py --profile newworld-e2e-v0228` boot with `--pref nosound=false`,
`SDL_AUDIODRIVER=disk`, a per-run `SDL_AUDIO_DISK_OUTPUT_FILE`, `NS_AUDIO_OUT_RECEIPT=1` and
`NS_QUIET_SHUTDOWN=0`. The capture path carries a fresh UUID. It must reappear in the scored
run's own `launch_env` (from the slot launch record), and the lease `rundir` must equal
`run_dir`; otherwise the result is FATAL-HARNESS. It scores the Shut Down alert sound: PASS needs
an audible native `[AUDIO-OUT]` burst after the Power-key request, plus PCM agreement. The PCM
count is byte-order free (frames with any non-zero sample), because SDL3's disk driver writes the
device's little-endian format, not the S16BE the emulator mixes. Evidence goes to
`audio-922.json` in the artifact directory. Exit codes: 0 PASS, 1 FAIL, 4 UNMEASURED or
FATAL-HARNESS; a lifecycle failure keeps `run_newworld.py`'s code.

**9.2.2 control-panel sound and SimpleText lanes ([#2087](https://github.com/khawkins98/NewSheep/issues/2087)).** `run_apps_922.py` has two lanes on a
private clone of the productivity disk, profile `newworld-e2e-v0228`, default VM policy ([#3451](https://github.com/khawkins98/NewSheep/issues/3451):
guest-controlled on that 256 MiB profile, so the guest starts VM; the lanes accept either policy
only with its witnesses).
The Make targets acquire shared admission and let the slot wrapper choose a free slot and
VNC port. Set `NS_E2E_SLOT=0..15` to request an exact slot. A direct `run_apps_922.py`
invocation needs an ancestor admitted by `tools/ns-boot-lock.sh shared` (or an existing
exclusive admission).
`make e2e-sound-panel-922` opens System Folder > Control Panels > Sound, waits for the Sound modal,
checks the current 640x480 slider layout using a fresh UI snapshot (or calibrated VNC regions
when window geometry is unavailable), and presses the Main Volume slider
thumb, and scores the same two instruments as `e2e-audio-922` but only for bursts between the
click and the panel's close, with none audible before the click; the Shut Down alert stays
host-quiet. The alert-list rows, Play and the Alert Volume slider made no sound in discovery and
are not claimed. `make e2e-simpletext-922` launches SimpleText, types a line, saves it, Quits to
Finder, shuts down authentically, then reads the file back from the stopped clone's HFS+
catalog. `make e2e-clipboard-922` (opt-in, [#3741](https://github.com/khawkins98/NewSheep/issues/3741)) is the same lifecycle with host clipboard
sharing on: long plain text (twice), a short token, styled text and a small image go onto a
private named host pasteboard (`NS_CLIPBOARD_PASTEBOARD_NAME`) and are pasted instead of typed;
each needs its `[CLIPBOARD] host import` receipt, the final token is copied back guest -> host
without being re-imported, and the token must be in the saved file. It never touches the host's general pasteboard.
It is the only lane that turns sharing on (argv `--noclipboard false`). Since [#3741](https://github.com/khawkins98/NewSheep/issues/3741) every e2e
launch passes `ss-slot-boot.sh --test-boot` through `sse2e/harness_boot.mark_test_boot`, which gives
`noclipboard true` when the prefs omit the key, and `config/test.prefs*.template` pin it for direct
launches, because the host pasteboard is external state shared with the person at the Mac and other
lanes ([#561](https://github.com/khawkins98/NewSheep/issues/561)). A new runner that boots through `sheep`/`ss-slot-boot.sh` must do the same
(`tests/test_harness_boot.py` enforces it). Hands-on `sheep boot` and SheepStation-launched lanes keep
the product default (sharing on). Both resolve `disk-apps-922` from `tools/assets.toml` through the shared sheep
resolver, which prefers `macos922-ref-20261229.dsk` (`disk-ref-922`) and falls back to the legacy
productivity disk. The existing `NS_E2E_APPS922_DISK` override wins over `NS_SHEEP_DISK_APPS_922`,
repo-root `assets/`, per-user `[paths] disk-apps-922`, and the legacy fixture location.
A missing explicit override never falls back. Supply an installed disk with volume `untitled`,
Sound in System Folder/Control Panels and SimpleText in Applications (Mac OS 9); resolution
alone does not qualify its contents. The source is cloned before launch and never booted writable.
Missing media retains `result.json` with a clear `missing asset` reason and UNMEASURED/exit 4;
clone or guest failures retain their existing failure classification.
Exit codes: 0 PASS, 1 FAIL, 4 UNMEASURED or INCONCLUSIVE.

**WP3 DEC-copy acceptance ([#3116](https://github.com/khawkins98/NewSheep/issues/3116)).** On a reviewed, freshly built checkout that includes
the WP3 phase observer, run from `SheepShaver/e2e`:

```sh
.venv/bin/python run_wp3_stage1.py --artifact-dir /path/to/fresh-evidence-dir \
  --binary-sha256 <whole-file-SHA-256> --revision <full-Git-HEAD>
```

The driver holds the supported `newworld-native-product-v0228` arm fixed and reuses the SimpleText
save/Quit and stopped-catalog readback. In this lane, Finder requires a fresh lease-bound
foreground receipt before selection text and again before Cmd-O, starting on the Desktop.
The guarded Cmd-O records a log boundary before sending the key. A later complete Finder and
Control Strip pair can authenticate the opened folder even when the first row arrives during
the key call. Continued input requires its own fresh Finder receipt within the dispatch deadline.
A retry requires the same prior parent window and a log without evidence of the requested open.
The installed WP3 control in [#3132](https://github.com/khawkins98/NewSheep/pull/3132)
verified foreground reacquisition, both Finder opens, the SimpleText save, and authentic
shutdown on Mac OS 9.2.2 / v02.28 / Coherent Memory / guest VM off with private installed
media. The historical one-tick Finder and Control Strip sequence from
[#3127](https://github.com/khawkins98/NewSheep/issues/3127) was verified by offline replay.

Each boot creates a private disk clone with the Software
Update schedule disabled and a fresh native NVRAM device. The decision sequence is control,
treatment, control, treatment, with a six-attempt total cap including harness nulls. A DEC
difference stops the campaign. Each claimed interval requires live DEC comparisons and a distinct
RFI pair witness on matching stable cell identities. The application check requires both
witnesses between authenticated SimpleText foreground snapshots before typing and after saving.
The wider interval through Quit is also scored. Shutdown requires live comparisons from the
request to the qualified Return dispatch and from that dispatch to authentic POWERDOWN. The
Return receipt identifies the one expected dialog, and Notification Manager coverage extends
through POWERDOWN. That coverage counts notifications installed and removed again between guest
idles, so WP3 keeps `NS_NM_TRACE` (not the `NS_NM_QUEUE` reader) and every WP3 boot runs with the
JIT fast path OFF by design; `result.json` records the `[JIT-FASTPATH]` line with
`jitFastPathOffByDesign`, and no WP3 timing is a product speed figure ([#3175](https://github.com/khawkins98/NewSheep/issues/3175)). Both arms carry the
same overlay. Actual dialog dismissal remains UNMEASURED. After four qualifying decision runs, two
lifecycle runs repeat the same treatments with the contract and save-record instrumentation off.
Keep `campaign.json`, per-run results, and raw phase, launch and emulator records together.
Exit codes are 0 PASS, 1 FAIL or FALSIFIED, 2 FATAL-HARNESS and 4 UNMEASURED.

**Guest Software Update and Shut Down ([#3011](https://github.com/khawkins98/NewSheep/issues/3011)).** Mac OS 9.2.2 schedules a weekly Software Update
check at first boot, stored in `System Folder:Preferences:Software Update Preferences` ('scpp'
1756), with the weekday mask `1 << dayOfWeek` of that boot (Sunday = 1; a Saturday first boot
stores `0x0080`). When it fires (one pinned-clock boot per cell): VERIFIED on the productivity
disk (Thursday first boot), Sat 18:30 and Sat 20:00 fire, Thu 20:00, Sat 18:00 and Sun 20:00 do
not (Friday was not probed); VERIFIED on `journey-g1` (Friday first boot), Sun 20:00 fires. The
INFERRED rule that fits every cell: two weekdays after the first-boot weekday, from that boot's
time of day (local, because the guest RTC is seeded from the host date). While the background
"Software Update Engine" runs, the guest clears a confirmed Shut Down dialog and never powers
off. `sse2e/guest_software_update.py` reads and edits the record and recognises the stall:

| Lane | Declared step (default) | Stall with the signature |
|---|---|---|
| `run_apps_922.py` (`e2e-simpletext-922`, `e2e-sound-panel-922`) | `--guest-su-schedule off`: weekday mask cleared on the private clone | `<LANE>-922-VERDICT: UNMEASURED(guest-software-update-running)`, exit 4 |
| `run_webview_variation.py` (`e2e-webview-*` guest phases) | `--guest-su-schedule off`: imports a per-run APFS clone of the source with the mask cleared, deleted after import | `UNMEASURED(guest-software-update-running): WebView variation ...`, exit 3 |
| `run_installed_target_check.py` (`e2e-installed-target`) | `--guest-su-schedule off` (the product gate must run every day; `as-installed` opts back in) | `shutdown=UNMEASURED(guest-software-update-running)`, verdict UNMEASURED, exit 3 |
| `run_nvram.py` (`e2e-nvram`, `tools/gates.sh nvram`) | `as-installed` in every stage, declared for its installed-target health stage, `NVRAM-LANE: ... su_schedule=as-installed` | health stage UNMEASURED; the other stages have no recognition |
| other packaged runners using `stop_authentically` | none (as installed) | still a failure, but the error names the condition (`GuestSoftwareUpdateStall`) |

`su_schedule=` values: `disabled-on-clone(sha=<x>)` (`<x>` is the first 16 hex digits of the
sha256 of the 20-byte record after the edit, not of the image), `already-off(sha=<x>)`,
`absent(no-prefs-file)` or `absent(no-scpp-record)` (nothing is scheduled, so the run is scored
normally), `as-installed`, `off-not-applied`. A disk the editor cannot read, or a record it does
not recognise (mask bits above 7), is refused as UNMEASURED. All lanes clone with APFS `cp -c`
only; the apps and WebView lanes refuse when that fails (installed-target keeps its older
full-copy fallback inside its own work directory, deleted at exit). `guest_su=` values (apps lanes, and
installed-target when a Software Update process was seen): `not-seen`,
`running(engine=<before>+<after> ui=<n>)`, `panel-seen(...)`: the panel app was sampled before
the request, which happened with the check ending in 7/7 runs but is not proof of it (one run
sampled the Engine again a tick later). Every lane decides with ONE predicate,
`guest_software_update.stall_excuse`, which grants UNMEASURED only when all hold: the outcome is
a Shut Down TIMEOUT (the emulator still running at the lane's bound; any exit, whatever its
code, is the lane's own verdict); no crash signature in the log as it stood at the timeout
(`SIGSEGV`/`SIGBUS`/`SIGILL`/`SIGABRT` report lines, `] FATAL`, `EXC-NK FATAL`, or a
`[HOST-QUIT]` the harness did not ask for); `$AF0` clear in every reading the log carries
(`[POWER-RECEIPT] AF0=`, `AF0-LIVE ... to=`, and ss-screen-verdict's DSErr status where the
lane has it; values other than `0000`/`ffff` refuse, and NO reading at all refuses); and the
signature: the Engine sampled AFTER the Shut Down request (`[APP]` or a `[POWER-RECEIPT]
app=`), no panel sighting before the request, and `[BOOT] dialog cleared`. An Engine seen only
before the request does not excuse a stall. Anything less stays FAIL; the outcome is never
PASS. Absence of a sample does not prove the
Engine was absent: `[APP]` is debounced. To pass Mac OS 9's own Software Update through a lane,
use `as-installed` on a firing day (or pin the guest clock with `NS_RTC_EPOCH` in a diagnostic,
not in a lane). For `make e2e-webview-shutdown-stall`, `macos922-import-source.dsk`'s `'scpp' 1756`
record (`mask=0x0020`, `stamp=2026-07-30 18:07:12`) fires weekly on Saturday from `18:07` local;
both `NS_SHUTDOWN_STALL_EXPECT=stall NS_RTC_EPOCH=3877531200` (`2026-11-14 20:00:00` Sat) and
`NS_SHUTDOWN_STALL_EXPECT=healthy NS_RTC_EPOCH=3879103029` (`2026-12-03 00:37:09` Thu) are
live-verified ([#3709](https://github.com/khawkins98/NewSheep/issues/3709)).
Exit codes for the new outcome are each runner's existing non-scored code (apps
4, installed-target 3, WebView 3); `stop_authentically` callers (install journey, golden path,
other packaged runners) still raise an `AcceptanceError` subclass, so they FAIL rather than pass.
Recognise the condition in one grep: `grep -a "Software Update Engine" boot.log`.

The audio runner (`run_newworld_audio.py`) requires a new or empty `--artifact-dir`;
it refuses to overwrite an earlier evidence packet. VNC/RPC operations and PCM/terminal
reads are bound to the original slot lease. Identity loss is **FATAL-HARNESS (exit 4)**,
not an audio verdict, and removes phase scores while retaining `refusal.json`. If the
guest's own pinned emulator exits under a live VNC/RPC action, the runner waits for the slot
wrapper to finish, re-checks the original lease, and records `FAIL` with
`failed_phase: guest-exit` and the wrapper's `slot_outcome` (`EXIT=`/`TIMED_OUT=`) ([#1879](https://github.com/khawkins98/NewSheep/issues/1879)). The
benchmark and workload runners write the same record to `guest-exit.json` (exit 3 and 1). An
exit that cannot be proved to be this run stays FATAL-HARNESS, with the reason in
`guest_exit_refusal`. Private
media and PCM remain at the reported `retained_work_dir` if cleanup ownership is uncertain
or the wrapper is still alive; do not remove them until the owned guest has exited.
SDL3 remains a control only, not SDL2 audio qualification. Audio thresholds and boot
budgets are unchanged.

**Underruns ([#1938](https://github.com/khawkins98/NewSheep/issues/1938)), reported, not gated.** An SDL3 binary prints
`[AUDIO] underruns=N refills=N idle_refills=N short_bytes=N short_ms=X callbacks=N driver=sdl3 when=...`
at exit and beside every periodic census sample. An underrun is a device refill where a guest
producer was live but delivered fewer bytes than SDL asked for, so the rest was padded with
silence. A refill with no live producer counts as `idle_refills`, not as an underrun.
`result.json` carries the final receipt as `audio_underruns` and per-phase
`underruns_delta`/`refills_delta`. `measured: false` or a `null` delta means no receipt was
printed, which happens on an SDL2 build or an older binary. That is unmeasured, not zero. No
threshold has been calibrated, so nothing fails on these numbers yet. The caller still owns the boot lock and functional load recording.

For semantic attribution, add `--boot-phases`. This enables the default-off
`NS_BOOT_PHASES` observer and writes `boot_phases` into `timing.json`: absolute
host-monotonic timestamps, offsets from machine setup, and adjacent durations for
authentic machine/JIT/Trampoline/68k, ATADisk/StartLib, System-version, and Finder
transitions. A reconciliation row keeps the wrapper-launch-to-setup edge and the
READY-marker-to-0.2-second-poll edge explicit; their sum with the phase span must
match the harness launch-to-READY interval within 2 ms of arithmetic/rounding error.
Missing transitions remain `UNMEASURED`; duplicate, non-monotonic, or
reordered transitions are `INCONCLUSIVE`. The parser never fills a gap from guest
Ticks or a nearby JIT log line. Because this is diagnostic instrumentation,
`--ab-kind timing` rejects it; practical performance claims still require an
observer-free run (normally with `--host-exclusive`).

Add `--boot-phase-sample` when the coarse ledger has already identified the
mount-continuation-to-SYSV interval and native stack attribution is needed. It
implies `--boot-phases`, validates the leased emulator PID against the pinned
binary, starts macOS `sample` after observing the mount-continuation marker, and
stops it after observing SYSV. The exact platform-counter delta is captured
inside the emulator at the semantic producers; the native sample can trail each
log line by the harness's 200 ms poll, so `timing.json` labels it as a sampled
subinterval rather than an exact phase duration. This is diagnostic evidence,
speeds up nothing, is default off, and remains forbidden in timing A/B.

For the [#381](https://github.com/khawkins98/NewSheep/issues/381) candidate release gate, use `make e2e-newworld RUNS=5`; the committed
baseline contract declares five as its minimum. For an ordinary performance point,
use `make e2e-newworld RUNS=3`. The harness repeats the
entire visual lifecycle, requires every run to pass, and writes
`artifacts/newworld-batch-<timestamp>/timing.json` with median, median absolute
deviation (MAD), and range for host launch-to-ready, host launch-to-exit, and
guest-ready time. PASS/FAIL/INCONCLUSIVE propagates across the batch; a failed
run can never be averaged away.

The batch writes one shared baseline manifest, but every constituent lifecycle re-measures the
exact binary/media/assets/profile/source/host identity before launch. This is intentionally
separate from the scenario key below: release provenance needs full SHA-256 identities, while
the sampled key remains only a performance-grouping identity.

### Native NewWorld ISO install gate

Run `make e2e-newworld-native-install` from `SheepShaver/`. It resolves the pinned 9.2.2 ISO,
creates a sparse raw 2 GiB target, and attaches the two files as separate devices on the shared
controller: read-only ATAPI master and writable ATA slave. It uses the same VNC/UIDUMP driver as
the packaged and OldWorld journeys to select the blank drive in Drive Setup, initialize it, and
drive the standard installer. The target must contain the authentic ATA/APM layout afterwards.

The proof does not stop at installer completion: a second process starts with the ISO absent and
the installed disk as ATA master, independently reaches `[SYSV] osVersion=0x0922` and settled
`[READY]`, dismisses the delayed first-boot Setup Assistant, and performs authentic Cuda
POWERDOWN. The ISO SHA-256 must remain unchanged. Artifacts and `lifecycle.json` are written below
the run's temporary `--work` directory. A 512 MiB target is known to fill during the full install
and produce a misleading source-read dialog; the 2 GiB default is intentional.

`run_native_atapi_install.py` owns the additive `phaseObservations` in `lifecycle.json`
(including the golden runner's install stage). Each attempt has a fresh `attemptId`,
`clockBasis: host-monotonic-wall`, and seconds-valued `observedMonotonic` events for installer
launch/READY, copy entry/Start submission/completion, and target, Restart, mutated-state and
restored-state launch/READY boundaries as reached. Copy boundaries come from the existing
installer phase observer. READY times are host observations at existing probes, not guest event
times; an absent/unreadable installer READY is `READY-unmeasured`. A single recheck at copy
entry can retain a later `READY-observed`, preserving the early unknown without backdating or
adding a waiter; an already observed READY is not repeated. Launch-request time includes
admission and queue delay. These are descriptive observations, not timing or progress acceptance.

Each event retains the existing kernel/HOME/slot-lease generation join when available, checked
against its existing boot directory's file identity and the attempt's start epoch. This accepts
macOS `/tmp` / `/private/tmp` aliases only after the owning raw lease join succeeds; missing
files/directories or mismatched identity are explicit `UNMEASURED`. Non-packaged boots currently lack that HOME join. An attempt ID binds the host
ledger, not an otherwise unmeasured guest. Generation is a point sample, not continuous custody.
Partial observations are retained incrementally in the same file with `observationStatus: partial`
and no lifecycle verdict; on an exception they include the original terminal error. The normal
completed lifecycle retains its existing verdict and fields. Missing later events prove neither
completion nor failure; malformed or unavailable optional observations preserve the original
journey outcome. The existing terminal lifecycle file remains required: malformed added metadata
falls back to the core record, while core serialization/write failures still propagate. These records
do not change guest clocks, inputs, timeouts or budgets.

**Copy-stage verdicts ([#3245](https://github.com/khawkins98/NewSheep/issues/3245)).** When the copy stage fails with a copy deadline or a guest exit,
`run_native_atapi_install.py` (every arm, so also `make e2e-siliconsheep-install` and the golden
path's install stage) and the legacy `run_siliconsheep_install.py` name the failure after the
installer emulator has been stopped and its exit counters drained. The verdict goes into
`installer-run-evidence.json` (`copyStageVerdict`, with every fact it used) and
`installer-copy-stage-result.json` (`verdict`, `verdictReasons`, `stallDespiteFix`); the legacy
runner writes `installer-copy-verdict.json`. Stderr gets an `INSTALL-COPY-VERDICT:` line and the
FAIL line ends with `[copy verdict: ...]`. The exit code and PASS/FAIL do not change, and there
is no retry. The rules live in [`sse2e/install_stall.py`](sse2e/install_stall.py):

| Verdict | Meaning |
| --- | --- |
| `DRIVER-UPDATE-STALL` | The [#3245](https://github.com/khawkins98/NewSheep/issues/3245) guest race. The guest was still running at the copy deadline, Start was submitted, Drive Setup ran (`[APP]`), Apple Software Restore never appeared (in `[APP]` or any post-Start UI step), the last post-Start capture matches the "Updating Apple hard disk drivers" status-label pin, the last UI sample is the Cancel-only sheet, and the `[ATA]` exit summary shows at most 32,768 sectors written (the driver rewrite; retained stalls wrote 947). `[$AF0]` must not show an error; when NS_UI_AUTH is not armed (set `NS_E2E_INSTALL_UI_AUTH=1`) the verdict says it is unmeasured. |
| `COPY-TIMEOUT` | The guest was still running at the deadline and had written at least 65,536 target sectors, which only Apple Software Restore's copy does. The copy was in progress; this says nothing about whether it would have finished. |
| `UNCLASSIFIED` | Anything else: a missing fact (no `[ATA]` exit line, no `[APP]` lines, no capture, no UI steps), a contradiction (Restore seen with no copy writes, a write count between the two bounds, a `[$AF0]` error), a guest that exited before the deadline (an external stop and a crash look the same in the log), or another copy-stage outcome such as the copy-error dialog. |

A single `DRIVER-UPDATE-STALL` is a known guest race tracked in
[#3245](https://github.com/khawkins98/NewSheep/issues/3245), not evidence about the change under
test; `COPY-TIMEOUT` and `UNCLASSIFIED` are. The manual recovery is in
[SheepStation/README.md](../../SheepStation/README.md#install-mac-os-922-on-a-new-disk). If the boot
log has `[INSTALL-PSN-FIX]` receipts from the emulator-side fix, the `summary boundary=exit` line
(or, without one, the last `boundary=ready` summary) is copied verbatim and its `status=` is the
"fix applied" fact: `applied` and `already-patched` mean the patch was in place; `guard-refused`,
`page-cut`, `signature-not-seen`, `disabled` and `hook-not-reached` mean it was not. No such line
means the binary has no fix. A `DRIVER-UPDATE-STALL` with the patch in place is reported as
**STALL DESPITE FIX**, and that one is evidence against the fix. While the copy runs,
`drive_installer` also logs once (never fails) when the Cancel-only sheet has been unchanged for
120 s with no Restore window. Not established: the verdict names the observable signature, not the
mechanism, and the sector bounds are calibrated on the 2-32 GiB SheepStation system disks.

**Installer launch-race canary ([#3272](https://github.com/khawkins98/NewSheep/issues/3272)).** Run the packaged copy stage twice with the
work-paced clock at 400,000 units per tick:

```sh
make -C SheepShaver e2e-installer-canary INSTALLER_CANARY_SEED=/path/to/preformatted.dsk
```

Use a stopped, preformatted 2 GiB ATA seed with an empty HFS+ target. Each arm gets a
private clone. The runner bypasses the host preformatter and records the seed hash.
Use the seed from the [original reproduction](https://github.com/khawkins98/NewSheep/issues/3245#issuecomment-7081279884)
when comparing against that result. The target uses the pinned universal 9.2.2 ISO,
v02.28 ROM, Coherent Memory, and guest VM off. It holds exclusive boot admission
without waiting for a quiet-host window.

The patch-off arm requires `DRIVER-UPDATE-STALL` at the 180-second copy deadline. The
patch-on arm requires `PASS` with a 420-second deadline to accommodate the installer's
600-tick wait. Both arms need runtime receipts for the deterministic clock and the
requested patch state. Under this recipe CleanupApp loses the race and Drive Setup
publishes its process serial number. [Poll-probe results](https://github.com/khawkins98/NewSheep/issues/3245#issuecomment-7081683979)

**Installer patch receipt ([#3245](https://github.com/khawkins98/NewSheep/issues/3245)).** A passing install is not evidence that the emulator's
installer patch worked: on a loaded gate host the race it prevents is rare. So both install
runners also judge the installer boot's `[INSTALL-PSN-FIX]` receipt
([`sse2e/install_patch_receipt.py`](sse2e/install_patch_receipt.py)) and an otherwise passing
install whose verdict fails exits 3 with `FAIL: installer patch did not apply (status=...); see
issue 3245`. The verdict goes into `installer-run-evidence.json` (`installerPatchReceipt`) and the
final `copy-phase.json` / `lifecycle.json`; the legacy runner writes
`installer-patch-receipt.json` and, for a failed copy, adds it to `installer-copy-verdict.json`.
A failing install only records it. The exit summary is used; the last `boundary=ready` summary
only when no exit summary printed (`summarySource` says which).

| Verdict | Meaning | Fails a passing install? |
| --- | --- | --- |
| `OK` | `status=applied` or `already-patched`. | no |
| `EXPECTED-OFF` | The launch asked for the stock code (`NS_E2E_INSTALL_PSN_FIX=0`, or `NS_NW_INSTALLER_PSN_FIX=0` in the slot launch record or, unpackaged, the runner's env) and the receipt proves it: `status=disabled`, `policy enabled=0 source=env`. | no |
| `NOT-APPLICABLE` | Out of scope: guest release other than universal 9.2.2, `NS_USE_JIT=0`, no boot log, or a copy stage that did not complete and never showed Drive Setup or Apple Software Restore in `[APP]` (Mac OS Install had not reached the launch helper whose compile the patch hooks). | no |
| `MISSING` | No `[INSTALL-PSN-FIX]` line: the emulator binary predates the patch. | yes |
| `NOT-APPLIED` | Any other receipt: `signature-not-seen`, `hook-not-reached`, `guard-refused`, `page-cut`, `disabled` with no explicit off request (or `source=default`), no summary, or an unknown status. | yes |
| `ARM-MISMATCH` | An off arm was requested but the patch reports itself applied. `NS_E2E_INSTALL_PSN_FIX` reaches packaged launches only. | yes |

Only the installer boot is judged: installed-disk boots never run Mac OS Install and print
`signature-not-seen` legitimately. `NS_E2E_INSTALL_PSN_FIX_CHECK=0` is the one opt-out, for a
diagnostic arm that boots a non-standard installer on purpose: the verdict is still recorded
(`enforced: false`), the run is not failed. Not established: `OK` counts a compile of the patched
words, not whether the race occurred.

**ROM.** Both non-packaged boots (installer and installed target) use the 9.0.1/v02.27 ROM by
default, through `newworld-native-atapi-922.prefs`. `--rom v02.28` runs both on the v02.28 ROM
that universal 9.2.2 media carries (`newworld-native-atapi-922-v0228` and its prefs); it is
refused for 9.2.1 and for `--packaged`, where SheepStation selects the ROM from the medium, and
`lifecycle.json` records it as `romRequested`. On 2026-10-18 `--rom v02.28 --inspect-initial`
passed (admitted `v02.28 header=ecc6f29a`, Finder, Drive Setup, authentic POWERDOWN), as did
the v02.27 control ([#2503](https://github.com/khawkins98/NewSheep/issues/2503)). A full v02.28 install through this runner has not been run, so the
default is unchanged. The golden path's install stage already installs 9.2.2 on v02.28 through
the packaged arm.

`make e2e-siliconsheep-install` drives the same guest journey through the packaged product's
production create, preflight, launch, and role-transition paths. It requires the manifest to keep
installer ISO and standalone system disk distinct, requires `target-pending` before target launch,
and accepts `installed` only after the ISO-free target publishes both 9.2.2 and settled Finder. It
honors the slot coordinator's bounded machine-wide benchmark lease before judging a launch; queued
work from another contributor is not evidence that the packaged process failed to start. It then
requires authentic Cuda RESET, a packaged `vm-samepid-restarted` (or legacy `restarted`) event on
the same emulator process (`#3360 Stage 3` retired exit-75 relaunches), generation-2 `[READY]` on
the ISO-free boot in the same boot log, and authentic POWERDOWN. The gate next creates a role-aware
backup, writes a sentinel into the target's APM-declared `Apple_Free` block as state B, and boots
state B to Finder. It restores state A through the production backend, checks the sentinel is absent,
and independently boots the restored ATA/APM disk to Finder before authentic Power Down. The bounded
host-side sentinel gives the whole-disk restore an exact byte observable without editing HFS+
metadata; every boot and shutdown transition remains a real emulator/guest run.

The copy lane also forwards three MMIO tools. NewWorld now uses sorted site lookup and exact-guarded
16-bit ATA Data specialization by default; `NS_E2E_INSTALL_MMIO_SITE_BINARY_SEARCH=1` and
`NS_E2E_INSTALL_MMIO_SITE_DIRECT=1` provide explicit positive-control arms whose harnesses require
reach. `NS_E2E_INSTALL_MMIO_SITE_CENSUS=1` records bounded exact addresses and makes overflow
inconclusive. Direct-mode mismatches retain the ordinary generic path. Use emulator selectors
`NS_JIT_MMIO_SITE_BINARY_SEARCH=0` and `NS_JIT_MMIO_SITE_DIRECT=0` for explicit rollback/A-B arms.
None of these single-run modes authorizes a timing claim.

### Packaged NewWorld system-disk import gate

Run `make e2e-siliconsheep-import` from `SheepShaver/`. The default private fixture is
`/Users/Shared/macemu/macos922-import-source.dsk`; set `NS_E2E_NEWWORLD_IMPORT` to another qualified
writable 9.2.2 ATA/APM system disk. The gate exercises the production capacity plan and create
transaction, requires a distinct managed `system.dsk` plus source SHA-256 provenance, and hashes the
source before and after the complete lifecycle. The managed copy must independently reach
`[SYSV] osVersion=0x0922` and settled `[READY]`, commit its provisional role, emit authentic Cuda
RESET for in-process same-PID Restart (`vm-samepid-restarted`), reach Finder again on the same
emulator PID, and finish with authentic POWERDOWN. Optical
media in either target log is a failure. A structurally valid disk that does not reach Finder is
not accepted as an installed-system fixture.

### Packaged NewWorld runtime optical gate

Run `make e2e-siliconsheep-optical` from `SheepShaver/`. The gate creates an isolated managed VM
from the qualified import fixture and first boots it with an empty, discoverable ATAPI drive. It
inserts the pinned 9.2.2 ISO through the production SheepStation command and emulator RPC, requires
the real guest installer window plus ATAPI block reads, powers down, and proves the retained ISO
mounts again on a second start.

Eject preserves guest ownership: VNC selects the mounted CD in Finder, verifies **Special → Eject**
is enabled, sends Command-E, and waits for the actual CD-icon region to return to the empty-drive
baseline before asking SheepStation to close and forget the image. Host detach alone is not accepted
as guest unmount evidence. The gate finishes with authentic Power Down and requires the source system
disk and ISO SHA-256 values to remain unchanged. The packaged backend/RPC boundary is exercised;
Tauri WebView clicks and native physical keyboard/mouse behavior are not claimed.

### Packaged NewWorld shared-folder gate

Run `make e2e-siliconsheep-shared-folder` from `SheepShaver/`. The gate imports the qualified
installed 9.2.2 fixture into an isolated library and connects only a temporary test directory
through SheepStation's production stopped-VM setter. Finder must mount the real ExtFS `Unix`
volume, open the host-seeded `host523.txt`, duplicate and rename it to `guest523.txt`, then reopen
that guest-created copy after authentic same-PID Restart (`vm-samepid-restarted`). It finishes
with authentic Power Down, compares both files byte-for-byte only after the guest process exits, and
verifies Disconnect replaces every repeated/path `extfs` preference with exactly one `extfs false`. An
absent preference is not disconnected on Unix: SheepShaver's platform default is the host root.

The no-forge boundary is binding: the harness creates only `host523.txt`; it never creates, copies,
renames, or rewrites `guest523.txt`, and it never points ExtFS at a user directory. The claim covers
ordinary data forks only, not resource forks or Finder metadata.

Finder opens are recorded ([#2519](https://github.com/khawkins98/NewSheep/issues/2519)). Every open is appended to `artifacts/open-attempts.json` and
copied into `lifecycle.json` as `finderOpens`. An open that does not converge writes
`artifacts/open-failure-NN-<name>.{png,txt,json}` and names a verdict in its error:
`OPEN-NOT-ACTED`, `OPEN-SLOW`, `OWNER-CHANGED`, `OPEN-OTHER-WINDOW`, `OPEN-WRONG-ITEM` or
`OPEN-UNMEASURED`. The `Unix` volume opens alone may re-issue Esc, the select and Cmd-O at most
twice, and only while a fresh qualified snapshot shows Finder as owner, the Desktop as the only
window, and no modal. Any other state fails at once. A pass that needed a re-issue prints
`shared-folder: open 'Unix' succeeded on retry N/2 (...)`. Each document open first re-checks
that Finder owns the keyboard with `Unix` in front. If it ends with the *other* journey document
open in SimpleText (`OPEN-WRONG-ITEM`: type-to-select picked the neighbouring name), the stage
quits that unmodified viewer once, checks that its host bytes are unchanged, and opens the target
again. It prints `shared-folder: open ... opened ... instead (OPEN-WRONG-ITEM)` and counts the
recovery as `wrongDocumentRecoveries` in `lifecycle.json`. Every other document failure still
fails. Finder desktop focus failures keep their
`Finder baseline windows did not close before desktop navigation` prefix. They now add a
`FOCUS-*` verdict and write `artifacts/focus-failure-NN-<site>.{png,txt,json}` with the state of
each round. If Finder is already seen on an empty desktop but has not yet been confirmed three
times when the window ends, one observation-only extension of up to 30 s follows, and it is
printed. The restarted boot waits for
`[EXTFS-NEWWORLD] install mounted` before opening `Unix`; a miss fails as
`ExtFS not mounted after Restart`. The stage arms `NS_ADB_KEY_TRACE=1` for diagnosis. Its
per-edge lines are capped at 64 per class per emulator process, so the edges of a late open can
go unprinted.

<a id="packaged-siliconsheep-webview-journey"></a>
### Packaged SheepStation WebView journey

Run `make e2e-siliconsheep-webview E2E_SILICONSHEEP_WEBVIEW_ARGS="--iso /path/to/macos-922-uni.iso"`
from `SheepShaver/`. The gate rebuilds the emulator and an opt-in `ui-test` app, creates an empty
temporary VM library, and clicks the actual macOS WKWebView. It substitutes only the native
file/folder-picker return values; ROM support checks, media preflight, VM creation, settings writes,
launch, disk recovery, and the emulator remain production code. The journey installs to the
WebView-created disk, verifies ISO-free target boot, authentic same-PID Restart, backup/restore and
restored boot, then reopens the same VM in the WebView to select one temporary Shared Folder and
exercise Start/Force Stop. Finally the [#523](https://github.com/khawkins98/NewSheep/issues/523) guest driver opens the host file, creates a byte-identical
copy through Finder, authentically restarts in-process, reopens the copy, and powers down.

The UI-test WebDriver plugins are Rust feature-gated and require the exact
`--ui-acceptance --library <isolated-path>` launch shape. An ordinary production build refuses that
mode before touching the requested directory and contains no WebDriver frontend chunk. Evidence
separates mocked native picker results, real WebView clicks/Rust commands, VNC/ADB guest input, and
post-shutdown host byte checks. It never points ExtFS at a user directory or authors the guest copy.

### NewWorld persistence and reboot gate

Run `make e2e-newworld-persistence` from `SheepShaver/`. The gate derives one faithful ATA artifact
with the pinned read-only `iso-921` HFS at locked partition 6 plus a 16 MiB writable HFS volume
named `NSPersistData`; it never writes the source. The boot lock is required by the verified Mac
OS 9.2.1 `xboo` original-media gate. The clean-room `.ATADisk` registers each bounded HFS partition
as a real guest drive. The data volume is seeded with the real SimpleText document `NSPersist381`.
The first boot opens, replaces, and saves its content, then performs authentic Cuda shutdown. The
host-side HFS reader requires exactly one matching catalog record with the expected data-fork
content. A second process boots the exact same ATA path, reopens the file, and shuts down
authentically. Both phases independently require the production NewWorld clock contract: explicit
timescale 1 plus a paired post-handoff interval of at least 10 seconds at 60.15 +/- 1.0 Hz, with
the host writers frozen and the authentic guest writer accounting for `Ticks`.

Evidence lands in `artifacts/newworld-persistence-<timestamp>/persistence.json` with source-media
before/after SHA-256, durable-media hashes at derivation/first shutdown/second shutdown, the HFS
path and CNIDs, two phase records with final guest-clock qualifications and copied launch logs,
and screenshots. The derived artifact is deleted after a passing
run by default; use `make e2e-newworld-persistence KEEP_DISK=1` to retain it. Guest input is
VNC-synthetic and is not represented as a physical mouse/keyboard test. Provenance or harness
failure is INCONCLUSIVE; a missing save, reopen, or lifecycle condition is FAIL.

### NewWorld real-application workloads

`make e2e-newworld-workload WORKLOAD=pinball-smoke` uses private host assets and is therefore a
local feasibility/performance gate, not a redistributable CI test. It expects the protected sources
`/Users/Shared/macemu/macos922-bench-ata-drv526.dsk` (asset `disk-boot-922-bench`) and
`/Users/Shared/macemu/e2e-apps.dsk`. Each run grafts
the apps HFS onto a disposable copy, seeds the stripped boot volume's missing `Desktop Folder`, and
leaves the source images outside the emulator's write path. The boot disk is the copy-only
`sheep media refresh-driver` output of the older `macos922-bench-ata.dsk`, whose pre-#526 generated
ATA driver does not boot on the v02.28 path ([#70](https://github.com/khawkins98/SheepStation/issues/70)). `sheep` refuses any `NS_M18_ATA_IMAGE` disk carrying
a known pre-#526 generated driver at launch; the workload media build also checks its graft
source first (`sse2e/media_preflight.py`), so the error names the asset to refresh.
`NS_E2E_ALLOW_STALE_ATA_DRIVER=1` admits one in both places for a run that measures stale-driver
behaviour on purpose.

The Pinball launch-dialog window remains bounded to30seconds. A missing five-second UIDUMP
observation is retried only within that original window; each request and pacing sleep is capped
to the remaining time, and a readiness reply arriving at or after the deadline is rejected.
This retries observation, not the application launch. Lease/guest-exit refusals and other errors
still propagate immediately. Missing snapshots and empty fullscreen windows never count as game
readiness. The retry contract is covered offline; a live recovery witness and a 5/5 Pinball run closed [#1873](https://github.com/khawkins98/NewSheep/issues/1873).

Folder navigation before the launch is observed, not timed ([#1863](https://github.com/khawkins98/NewSheep/issues/1863)): after each Cmd-O the runner
waits up to 10 seconds for UIDUMP to report the opened window (`E2E Apps`, then each workload
folder) as the front window, and refuses to type the next name otherwise. The deadline covers each
request and its assessment, a reply at or after it is rejected, only a missing reply is retried,
and every observation is kept in `finder-navigation.json`. The input sequence itself is unchanged.

The Pinball gate requires UIDUMP to report `sys=9.2.2`, opens `E2E Apps:3D Pinball Demo`, dismisses
the demo's observed Sierra-folder alert, and refuses to profile until the `Ultra Pinball` window is
visible. Its fixed 13-second input sequence starts a game, launches the ball, and exercises both
flippers and nudge. Acceptance then requires three Finder-owned UIDUMPs after the final `[APP]
Finder`, a stable cache generation, qualified zero-overflow CPU attribution, authentic Cuda
POWERDOWN, exit 0, and `BOOT-VERDICT: PASS`. Artifacts include lifecycle screenshots, UIDUMPs,
`result.json`, and `jit-phase-profile.json` under `artifacts/newworld-pinball-smoke-*`.

Because the input window is deliberately fixed at 13 seconds, `activity_s` is a lifecycle check,
not a performance score. Use `RUNS=3` for A/A calibration; the batch reports medians and CV for
guest instructions, generated entries, dispatch/chaining, and interpreter-boundary work completed
per host second. It binds every child to one emulator SHA-256, Git revision, boot/apps hashes, input
sequence, and activity-frame pHash. A/A is labelled suitable for small A/B only when the two core
throughput rates are below 5% CV and all activity pHashes remain within distance 8.

Each repeated run also records read-only host-contention snapshots before/after the lifecycle and
at both measured-activity boundaries. Any other `SheepShaver` or `qemu-system-ppc` process using at least 5% CPU
marks the timing non-qualifying even if its medians look favorable; the run and raw measurements
remain archived. The harness never signals or terminates the competing process. `summary.json`
publishes `host_contention_qualified`, `timing_qualified`, and explicit `qualification_reasons`.

```
make e2e-newworld-workload WORKLOAD=pinball-smoke RUNS=3 HOST_SAMPLE_SECONDS=10
```

The optional host sample must fit entirely inside the activity window and archives macOS `sample`
output from the lease-owned emulator PID. Once A/A qualifies, a treatment uses the existing
counterbalanced schedule and explicit same-binary launch provenance:

```
make e2e-newworld-workload-ab WORKLOAD=pinball-smoke \
  AB_ENV=NS_EXPERIMENTAL_GATE AB_A=0 AB_B=1 RUNS=3 EXPERIMENT_ID=my-treatment
```

For the default-off invalidation experiments, selector `1` enables the target-chain index and `2`
adds the bounded block-leader lookup. Compare `AB_A=1 AB_B=2` to isolate block-victim lookup; do
not compare `0` with `2` and attribute the combined difference to the block treatment alone.
`NS_JIT_INVALIDATION_FLUSH_PROFILE=1` is an observer-only mechanism run that adds patch-page and
page-run geometry to the frozen invalidation profile; it does not change the actual flush span.
The first Pinball capture measured 8.023 GB of cumulative requested min-to-max maintenance spans
versus 3.836 GB across 272,570 projected contiguous page runs for 1,101 requests (~248 calls/request).
These repeated lengths are neither memory allocation nor measured RAM traffic. Treat that as a
measured negative for naive exact-4-KiB-run flushing, not a categorical selective-flush or timing
claim: the observer has no gap histogram or direct host-cost measurement, the host was contended,
and it deliberately changed no production behavior.

`NS_JIT_CHAIN_OWNER_PROFILE=1` independently records the source translation owning every chain
patch location. Identity is the guest leader plus exact generated-code entry, so recompiling the
same guest PC does not make an old site look live. The frozen invalidation object adds live/stale
patch attempts and successes, live/stale registered and patched occupancy at stop, and reversion
classifications for owner state both when patched and when reverted. This is observer-only: it does
not skip, retire, reuse, or otherwise change a chain site.
The first authentic Pinball capture classified 5,184,788 of 5,185,150 reversions (99.993%) as stale
both at patch and revert time, with exact live+stale reconciliation. It also observed 5,185,150
successful stale-owner patches versus 361 live-owner patches and 19,129 stale registrations at
phase stop. This is mechanism evidence only: two active QEMUs disqualified timing.

Stale-owner re-patching suppression is the default. During runtime target back-patching, it leaves
an unpatched site alone when the exact owner translation is no longer the current block-cache entry.
Set `NS_JIT_CHAIN_SKIP_STALE_OWNER=0` for the legacy/rollback arm; absence, empty, or any nonzero
value selects suppression. It reports `ownerPatchesStaleSkipped` when co-armed with the owner
observer. It does not retire/reuse metadata, overwrite generated code, or bypass reversion of an
already-live branch. Both arms already perform the exact owner-liveness lookup.
For a mechanism run, set `NS_E2E_CHAIN_OWNER_PROFILE=1`; the workload runner passes the observer
explicitly into the isolated emulator launch and records it in launch provenance. It is a timing
observer and therefore disqualifies a benchmark timing claim.
The first passing treatment capture skipped 5,193,510 stale-owner patches, performed zero stale
patches, and reverted 312 live-owner sites with exact reconciliation. It did not reduce metadata
occupancy or lookup scans. Preserve the failed `skip-stale-owner-v1` artifact as INCONCLUSIVE: it
hit the pre-install PROGRAM-vector stop before the treatment marker; `v2` reached the marker and
completed the full lifecycle. This graduates a semantically dead-write removal, not a measured net
speedup; the capture's competing emulators disqualified timing.

`NS_JIT_CHAIN_RECYCLE_STALE_OWNER=1` is the default-off follow-up. It unlinks and reuses metadata
only for an exact stale owner whose branch is already restored; it never retires a patched site or
reuses generated code. Co-arm `NS_E2E_CHAIN_OWNER_PROFILE=1` to publish
`ownerSitesStaleRecycled`/`ownerSitesReused`. The first same-binary one-pair mechanism run recycled
and reused 25,680 slots, avoided all drops (control 21,637), kept generation stable, and matched the
activity pHash. It also retained more live chains and therefore increased later live reversions;
timing was contaminated and is not evidence. Use `RUNS=1` only for this kind of explicit A/B
mechanism diagnostic: it now schedules `A,B`; A/A calibration still requires at least two runs.

Generated-entry and guest-instruction rates prove repeatability of work performed, not where host
time was spent. A speedup claim still requires low-noise A/B plus the phase-matched host sample or
another direct host-cost measurement.

The staged `Classilla 9.3.4b` package is a **source/build workload**, not yet a runnable browser:
launching its built viewer reports that `NSRuntime` cannot be found. The archive contains the
CodeWarrior `_NSRuntime.mcp` project/source but no built runtime library. Obtain or build the matching
runtime before adding browsing-time automation; do not classify that dependency dialog as a browser
launch. Host directory trees extracted by `unar` can be installed without losing resource forks with
`tools/install-hfs-tree.py --source DIR --disk HFS.dsk --destination NAME`; the destination must not
already exist.

An explicit `--env` overlay, including the named OFF/ON gate used by the counterbalanced A/B
runner, is recorded as a baseline deviation. The shared manifest still proves the canonical base
inputs and exact binary, but `timing.json` labels the effective experimental launch
`baseline_qualification: non_qualifying`; a performance PASS is not a release-baseline claim.
Every child revalidates the shared manifest and receives the same parent-selected binary path.

Boolean A/B selectors use `--ab-env NAME` with values `0` and `1`. For an enumerated
selector, pass the exact arms explicitly; for example, indexed JIT invalidation must compare
the legacy path with the block-leader index using
`--ab-env NS_JIT_INVALIDATION_INDEXED --ab-off-value 0 --ab-on-value 2`.
The harness retains the counterbalanced OFF/ON labels, but records and verifies `0`/`2` in
each scenario and launch. This distinction is load-bearing: value `1` enables only the chain
index and would not test the block-scan optimization nominated by the native boot profile.

The validated RAM block-lookup front cache defaults on; `NS_JIT_BLOCK_FRONT_CACHE=0` is its
rollback arm. It accelerates repeated dispatcher lookups but always validates the exact guest PC
and live code pointer before use; a collision or invalidated entry falls back to the authoritative hash.
`NS_JIT_BLOCK_FRONT_PROFILE=1` enables the same cache plus exit-time hit/miss counters and is
observer-only: its per-lookup increments make elapsed time ineligible as treatment evidence.

Before trying to qualify a small treatment on an unfamiliar host, run the same exact selector
value in both schedule positions:

```sh
e2e/.venv/bin/python e2e/run_newworld.py \
  --profile newworld-e2e --runs 3 --ab-kind timing \
  --ab-env NS_JIT_INVALIDATION_INDEXED \
  --ab-off-value 0 --ab-on-value 0 --aa-calibration \
  --pref fastappletalk=true --host-exclusive
```

`--aa-calibration` is deliberately narrower than an "allow identical arms" escape hatch. It
requires an environment selector, explicit equal values, the observer-free 3+3 timing schedule,
and the ordinary exact-scenario/binary/lifecycle checks. The summary sets
`comparison_kind: aa_calibration`, `timing_claim: false`, `performance_claim: false`, and
`treatment_claim: false`. It retains the three adjacent schedule pairs and reports each signed
launch-to-ready difference plus the absolute difference as a percentage of that pair's mean. Its
PASS means the six authentic
lifecycles and calibration completed; it is a measured short-timescale noise observation, not an
optimization win, acceptance threshold, or substitute for a later 0-versus-2 treatment A/B.
The host-exclusive admission/interference gate remains independently binding.

Observer cost is a separate measurement kind, not an exception to the timing
gate. Build first, then `make e2e-newworld-jit-profile` runs an observer-free
4+4 A/A calibration followed by a 4+4 absent-versus-armed comparison on one
pinned binary under one machine-wide lease. Its `AB/BA/BA/AB` adjacent-pair
order gives each arm two first and two second positions, so a monotonic drift
does not become the median observer effect. The literal
`__UNSET__` sentinel is recorded by the parent but never forwarded—`NAME=0`
would still arm a presence-based observer. The ON arm must emit its
`[JIT-RUN-PROFILE]` liveness row on every run and the OFF arm must emit none.
Any existing profiler slot-saturation warning invalidates the comparison; a
qualified summary records zero dropped observations per run instead of silently
treating an overflowed retained subset as the target rate.
`NS_JIT_PROFILE` is one composite observer: it increments every generated block
body, updates a map and reads the host clock twice around every dispatcher-entered
native block, counts every interpreter fallback, and performs slot/classification
work for each compiled block. The summary retains all sixteen raw artifacts and
reports launch-to-Finder-READY overhead relative to the untreated arm; it is not
a direct CPU-time attribution. The outer lease excludes foreign emulators but
allows ordinary host activity. Each run records unrelated CPU during its actual
launch-to-READY window; only the released campaign may claim when every A/B
pair's median-load imbalance is no worse than the worst same-lease A/A pair.
Raw child A/B results cannot claim. Timing-treatment, performance, and treatment
claims remain false. Only observers with an explicit
liveness/rate contract are admitted; add that contract before generalizing the
runner to another diagnostic.
If the lease census sees a foreign emulator, the current result is retained and
the remaining schedule stops immediately because later runs cannot repair that
batch-wide contamination.
The A/A maximum adjacent absolute variation must be at most the predeclared 5%
Finder floor. If calibration cannot resolve that floor, the campaign stops
before A/B and remains `INCONCLUSIVE`; a noisy calibration can never publish an
observer-perturbation claim. Admission failures are also retained as explicit
`observer_campaign` artifacts with `observer_perturbation_claim: false`, even
when no lifecycle child was launched.

Completed treatment timing batches also record `treatment_comparison`: all three adjacent pairs
are normalized to treatment-minus-control even when the schedule order reverses. Negative values
mean treatment was faster. This is arithmetic evidence, not an automatic practical-effect or
reproduction verdict; apply the workload's predeclared floor separately.
The outer runner's three internal lease variables are retained in each child's launch
environment, but omitted from release-baseline ambient validation only when they match the
resolved active lock, its exact owner-prefixed token, canonical evidence path, and the live
current-process owner or a verified ancestor.
Partial, mismatched, forged-path, malformed-token, and stale-owner tuples remain visible to the
baseline validator and are rejected; this exception cannot hide arbitrary experimental controls.
Batch directories are canonicalized before spawning children because child boots run from the E2E
directory while callers commonly launch from `SheepShaver/`; relative paths therefore retain one
parent/child coordinate and cannot turn valid child timing files into an empty batch summary.

The Rage128Ps Metal cache has a narrower mechanism runner. First run
`make e2e-rage128ps-metal-aa`; only its same-binary qualified A/A summary can license
`make e2e-rage128ps-metal-ab BASELINE_SUMMARY=…`. Each batch holds one machine-wide lease across
a fixed 3+3 schedule; the treatment counterbalances cache off/on. It launches the clone-isolated Deus Ex census and requires
the semantic game-viewport gate, heartbeat-quiet launch provenance, a clean child exit, and a
non-vacuous `[ATI-HOST-3D-RESOURCE]` timing record from every arm. Its normalized
`timing_handled_us_per_call` includes validation, staging, GPU wait, and readback. Total calls must
conserve exactly as handled plus fallback with zero unclassified calls, so a changed fallback mix
cannot manufacture the cache comparison. `performance_claim` remains false; `end_to_end_claim` is
bounded to authenticated viewport cadence and can become true only after its independent unanimous
direction and practical-effect gates. This does not measure guest frame rate or establish general
acceleration.

The same runner's `--treatment defer` mode is the release gate for the combined queue. Use
`make e2e-rage128ps-defer-aa`, then pass its qualified `summary.json` to
`make e2e-rage128ps-defer-ab BASELINE_SUMMARY=…`. It fixes the resource cache on and explicitly
sets `NS_M18_RAGE128PS_3D_TIMING=0`: the timer's per-draw contract deliberately makes batches
sequential, so enabling it would test the wrong path. Queue-off must have zero compatibility
attempts and no terminal defer record. Queue-on requires exact enqueue/execute drain, all attempted
batches compatible and handled, zero batch/CPU/ownership/capacity fallback, a nonzero union-bounds
subset, and matching terminal queue/Metal attempt totals. Both arms still require the authenticated
ten-second changed-scanout boundary, heartbeat-quiet launch, semantic viewport/final frame, clean
exit, unchanged binary, and one continuous whole-host lease. A qualified treatment may make only
the bounded viewport-cadence claim after unanimous pair direction and the 5% practical floor; it
does not create per-draw timing, engine-FPS, or general-performance evidence.

When the host cannot pass quiet admission, use the explicitly separate
`e2e-rage128ps-defer-busy-aa` and `e2e-rage128ps-defer-busy-ab` targets. Busy mode does not raise
the CPU ceiling or claim exclusivity: it acquires the same coordinator lease immediately, records
unrelated per-process CPU throughout each child and requires adjacent arms' median unrelated load
to agree within 25%. A competing emulator must have the same exact PID set in both arms and its
sample occupancy must agree within 10 percentage points. Its schema labels the host condition
`busy-observed` and exposes only `contended_viewport_pacing_claim`; its baseline cannot license the
quiet-host A/B lane (or vice versa).

Each run also records a stable `scenario.key` derived from the resolved profile
and prefs plus sampled content identities for the source ISO, ROM, and optional
Trampoline. It deliberately excludes Git/build state and transient ATA-wrapper
paths, so timings from different commits can be grouped as the same workload.
The literal BOOT-SIG remains stricter launch provenance and legitimately differs
when a per-run path differs. The local history is migrated in place when the
`scenario_key` column first appears; older rows remain intact with a blank key.

## How it works (the signal-driven design)

The harness is **driven by deterministic signals the emulator emits from its idle hook**
(`SheepShaver/src/emul_op.cpp`), not by fixed sleeps or screenshot-scraping:

- **`[BOOT] idle …`** — first Process-Manager idle (boot-ready).
- **`[READY] desktop settled …`** — the Finder has been frontmost + non-modal for a ~2 s dwell (a
  more robust "desktop actually usable" marker than first-idle).
- **`[APP] frontApp='…' modal=N win=0x… title='…'`** — fires on a frontmost-app / modal / window-title
  change. The benchmark **gates** on these: it waits for `Speedometer` to launch and for the
  `All Done!` alert title, and each drive step proceeds the instant the guest reaches the next window
  state (printing `[gate] <step>: Xs`) and **resends a key that didn't take** — so it's faster than
  fixed sleeps and never races. See the signal table in "What it verifies".
- **Shutdown** is a host→guest hook: `SIGUSR1` → the emulator injects the ADB Power key, waits for
  the Shut Down dialog (gated on it being modal), confirms with Return (resending if needed), and the
  guest runs its *real* shutdown → `OP_POWEROFF` → "Shutdown complete." → clean exit.

Not every step is signal-gated: the runners still contain 398 `sleep` call sites (160 outside a
polling loop). [`READINESS-WAITS.md`](READINESS-WAITS.md) inventories them, says which ones stand in
for a guest state, and ranks the candidates for a bounded predicate ([#1863](https://github.com/khawkins98/NewSheep/issues/1863)).

The `runner` spawns the emulator + captures the log; `observe` parses the signals; `scenario` is the
ordered drive logic; `vnc` is the thin keystroke/screenshot client. Each is unit-testable in
isolation (see "Offline unit tests").

- **Design + full rationale:** `docs/archive/2026-06/superpowers/specs/2026-06-04-e2e-vnc-harness-design.md`
  (§14 shutdown hook · §15 benchmark · §17–§20 SDL3/signal-gating/robustness · §16 open work)
- **Plan:** `docs/archive/2026-06/superpowers/plans/2026-06-04-e2e-vnc-harness-p1.md`
- CI integration is **future work** — it requires the macOS-runner conditions below.

---

## What it verifies

The emulator emits deterministic lifecycle signals from its idle hook (`emul_op.cpp`):

| Signal | Meaning | Stream |
|--------|---------|--------|
| `[BOOT] idle frontApp='…' modal=N win=0x… title='…' ticks=N (Xs)` | first Process-Manager idle (boot-ready); the smoke checks `frontApp='Finder'` + `modal=0` | stderr |
| `[READY] desktop settled frontApp='Finder' menubar=N modal=0 ticks=N (Xs)` | the desktop has been Finder-frontmost + non-modal for a ~2 s dwell — a more robust "actually usable" marker than first-idle | stderr |
| `[APP] frontApp='…' modal=N win=0x… title='…' ticks=N` | fires on a frontmost-app / modal / front-window-title change. The benchmark **gates on this**: it waits for `frontApp` containing `Speedometer` (launch) and for `title='All Done!'` (suite finished), and each drive step is signal-gated (look for `[gate] <step>: Xs` in the run output), not fixed sleeps. | stderr |
| `Shutdown complete.` | the guest ran its real shutdown (flush/unmount) | **stdout** |
| `PPC-JIT-A64: session …` + exit 0 | host process exited cleanly (atexit ran) | stderr |

`win=` is the front WindowRecord pointer and `title=` its title (sanitized; a literal `'` becomes a
backtick); background-extension churn frames are suppressed. A force-kill (timeout) or a
`frontApp != Finder` / `modal=1` idle is a **FAIL**, not a pass. A `'?'` no-boot-disk boot usually
means a stray SheepShaver still holds the disk image. The runner never kills by name: its preflight
refuses to launch if the named image is held; if it still hangs, a host restart clears graphics/VBL
degradation from many prior launches.

### Benchmark history

`make e2e-newworld-bench` runs the same complete Speedometer 4.02 workload on the supported
NewWorld 9.2.1 profile. It derives a disposable ATA image by grafting the private benchmark HFS
volume onto the canonical locked NewWorld boot disk, never mutates either source, and archives to
`artifacts/newworld-benchmark-history/`. The score schema is identical, but the separate history
root plus each run's `provenance.json` prevents unlike OldWorld/NewWorld profiles from being
silently treated as one longitudinal series. Use `make e2e-newworld-bench RUNS=3` for a median/CV
batch. The guest saves exactly one evidence file: the unrelated Machine Records quit prompt is
declined.

For optimization work, the generic same-binary gate is:

```
make e2e-newworld-bench-ab \
  AB_ENV=NS_EXPERIMENTAL_GATE AB_A=0 AB_B=1 RUNS=3 EXPERIMENT_ID=my-treatment
```

It runs the counterbalanced `A,B,B,A,A,B` order, injects the selected value explicitly through
`sheep boot --env`, hashes the actual launched executable, and fails closed if the launch or
archived history row does not match the scheduled treatment. `make e2e-newworld-bench-profile`
adds a phase-local JIT profile around Run All through All Done. Its hot-block counts come from the
generated chain-entry counters, not the C dispatcher; cache-generation changes make native-PC
attribution inconclusive. Set `HOST_SAMPLE_SECONDS=N` to archive an optional macOS `sample` of the
leased emulator PID inside the same scored phase. The same frozen JSON also reports CPU-side work
that generated entry counters cannot see: exact `{pc,opcode}` inline fallbacks, cached-interpreter
blocks with up to 16 retained guest words, uncached interpreter instructions keyed by
`{pc,opcode,executeDepth}`, and JIT/interpreter edge totals. These hot-path tables are fixed-size and
allocation-free; `cpu.qualified` is false if any `cpu.overflow` member is non-zero. Do not treat an
idle-spin block's entry count, a generated block's static AArch64 instruction count, or a fallback
count as host-time attribution without a phase-matched sample or treatment mechanism control.

After a passing `make e2e-bench`, the harness saves Speedometer's **text report** in-guest
(Cmd-T → "Save Text Report" → the deterministic name `e2e-report`), extracts it
host-side with **hfsutils** (no extra boot, reading the unmounted run-copy image directly), and
archives each run to the gitignored `artifacts/benchmark-history/<timestamp>/` (raw `report.txt`,
`scores.csv`, result PNG) plus an append-only `history.csv`. It prints the delta vs the previous
run:

A nonempty default filename is replaced only when a fresh UIDUMP identifies one focused,
complete live TERecord. The helper edits once and waits for the exact `e2e-report` name in the
same field before Save; blank, partial, or stale readback cannot activate the file list. A
preseeded report still requires the real Replace dialog. Dialog completion alone does not
qualify the exported report: extraction and report-content checks remain separate.

```
benchmark history: 2026-06-05T18-57-13  (vs 2026-06-05T18-54-50)
  CPU            63.864 ->      66.035  (+3.4%)
  Graphics       39.185 ->      39.640  (+1.2%)
  Disk            9.052 ->       9.650  (+6.6%)
  Math        11810.757 ->   12614.100  (+6.8%)
archived: artifacts/benchmark-history/2026-06-05T18-57-13/
```

This is **collect + report only** — the numbers never fail the lifecycle run; they're for tracking
JIT/boot performance over time. They are comparable only when `CONFIG-FP` proves timescale 1 and the
paired guest clock is measured for at least 10 seconds at 60.15 +/- 1.75 Hz with bounded per-sample
cadence. OldWorld first proves the signature-derived ROM producer is reachable, then claims guest
ownership only after two consecutive 60.15 Hz residual intervals (`Ticks` minus every named host
writer); the translated-block-boundary hit count is evidence of reach, not a per-Tick counter.
Every run writes
`benchmark-guest-clock.json` (including the paired DEC endpoints) and adds
`guest_clock_hz`, interval, and validity to history; an unqualified current row prints
`NOT COMPARABLE` and no score delta, and batch summaries exclude it. The benchmark runs on a throwaway per-run clonefile copy of the
disk, so nothing accumulates on the master image. Needs `brew install hfsutils` (checked by
`make e2e-setup`; without it the run still passes, just skips history).

**How the unattended shutdown works** (non-obvious): the Power-key shutdown hook only raises the
Shut Down dialog at the **Finder**, not over a frontmost app — so after saving, the harness
quits Speedometer through the shared VNC/UIDUMP driver. Cmd-Q starts the chain; UIDUMP verifies each
dialog and the driver accepts enabled defaults or explicitly named `New`/`Replace` controls. The
gate then requires three fresh snapshots with no Speedometer windows and the Finder backdrop before
requesting Power. A failed quit captures `benchmark-shutdown-failure.png` and does not issue a
misdirected shutdown request.

**Less-noisy measurement — `NS_E2E_RUNS=N`.** A single run is host-load sensitive, so for a trend
point run several and let the harness aggregate:

```bash
NS_E2E_RUNS=3 make e2e-bench   # 3 boots, then a batch summary:
#   benchmark summary (3 runs) — median ± run-to-run noise:
#     CPU         64.000  ± 0.2%  [63.900..64.200] n=3
#     Math     12000.000  ± 0.1%  [11990.000..12010.000] n=3
#     Disk         8.000  ±34.4%  [5.000..12.000] n=3  <- noisy, treat with caution
```

It reports the **median** (robust to a one-off spike) and each metric's **CV%** (run-to-run
noise), flagging any metric above 5%. The CV% is measured *per batch* and reflects **host
state**, so use it as a "is this measurement trustworthy?" signal:
- On a **quiet** machine, compute metrics (CPU/Math) settle to <1% and **Disk** is the noisy one
  (I/O, tens of %) — trust CPU/Math for JIT-perf trends, not Disk.
- Under **host load**, CPU contention makes *everything* noisy (we measured CPU/Math ~7% on a
  busy host) — if the whole batch is flagged noisy, the numbers aren't reliable; re-run on an
  idle machine with more runs (`NS_E2E_RUNS=5`).

**`PR` (PowerRating) is deliberately not trended** — it's a disk-weighted composite, so it
inherits Disk's noise and misleads as a "performance" number (and it's panel-only anyway). We
trend the component scores instead.

---

## Prerequisites

1. **A logged-in macOS GUI session.** SDL opens a real window (you can watch the boot on screen),
   which needs an active WindowServer. This will **not** run over a bare SSH session with no
   desktop, and there is no Xvfb equivalent on macOS. (A self-hosted CI Mac must auto-login.)
2. **SheepShaver built** — `SheepShaver/src/Unix/SheepShaver` exists (see build below).
3. **Python 3** — the harness venv (`pytest`, `pytest-xdist`, `Pillow`, `imagehash`, `machfs`,
   `pyflakes`, with `shm` / `RpcConsole` as the default console transport and no `vncdotool`
   dependency) auto-installs on first `make e2e`; no manual setup.
4. **Assets** (large, not redistributable). `make e2e` (9.2.2) resolves `rom-newworld-922` and
   `iso-922` through the `sheep` launcher's `assets.toml`, like every NewWorld profile; run
   `tools/sheep doctor` to check them. The **three harness assets** below serve `make e2e-oldworld`
   and `make e2e-bench` — a ROM + boot media. They live in the gitignored
   **`assets/`** directory; drop a **symlink or copy** there and the harness finds them. See
   **[`assets/README.md`](assets/README.md)** for what each is and a one-line symlink setup. Missing
   asset → `make e2e-oldworld` fails fast with a message pointing back there.
   - **`assets/rom.rom`** — an OldWorld PowerPC Mac ROM (boots the emulated Mac).
   - **`assets/smoke.iso`** — a read-only bootable Mac OS 8.x CD (the smoke medium; read-only ⇒ can't
     get dirty ⇒ reproducible). Used by `make e2e-oldworld`.
   - **`assets/bench.dsk`** — a writable Mac OS 9 + Speedometer disk (copied per-run). Used by
     `make e2e-bench`, or the smoke with `NS_E2E_MEDIUM=disk`.

   Resolution order per asset: env var (`NS_E2E_ROM` / `NS_E2E_ISO` / `NS_E2E_DISK`) → `assets/` →
   a legacy `/Users/Shared/macemu/` default. The *prefs* are NOT an asset — they're rendered per-run
   from the tracked `config/*.template` files.

---

## Quick start

```bash
cd SheepShaver
make e2e-setup    # FIRST TIME: `sheep doctor --fix --require e2e` — the one doctor, in setup mode
make e2e          # smoke: build, boot, clean-shutdown, assert exit 0   (PASS / non-zero FAIL)
make e2e-bench    # benchmark: boot Mac OS 9 + Speedometer, drive the suite, capture results
make e2e-workload # real-app workload: launch a real app, time its render via screenshot/pHash,
                  #   export a per-workload perf row. WL=<name> picks the workload (default fractal-carbon)
make e2e-test     # offline harness tests (no emulator / assets / GUI)
make e2e-test-host-integration  # macOS DiskImages and host C++/VNC fixtures
make e2e-modifier-fidelity  # right-hand modifier keys: distinct on the bus AND honoured
                            #   by the guest (needs assets/finder.dsk; SKIPs without it)
make e2e-guest-layout-fidelity  # physical Y and dead-key behavior on a stopped 8.6 clone
                                #   (NS_E2E_FINDER_DISK=.../macos86_fresh.dsk)
```

On macOS, `make e2e-test` runs the fast lane. The `e2e-offline`, `task*`,
and `full*` gates and `make test-all-offline` also require
`e2e-test-host-integration`. Its marked fixtures exercise HFS+ image creation
and attachment, DMG conversion, extracted C++ restart code, and paced TCP
through real LibVNCServer. The target runs serially under a per-login
DiskImages lane lock. A required host skip is UNMEASURED. The scored gates
retain separate logs and JUnit results for both stages in one head receipt.

On Linux, `make e2e-test` and CI run the full collection with the existing
platform and tool skips. Direct pytest from `SheepShaver/e2e` defaults to all
cases and one process, so file and node selectors work for host tests too.
Use `--e2e-lane=fast` to select the fast lane explicitly. Pytest prints the
slowest test phases and warns when a fast case takes five seconds or longer.

**An alert left on screen is judged, not hidden by the Finder pixels (`--system-alert`).**
`run_newworld.py` (`make e2e`) and `run_installed_target_check.py` arm a read-only Notification
Manager reader on functional runs and judge, at shutdown, any Notification Manager alert still
posted, any unplanned dialog that came frontmost after `[READY]` (`[APP] modal=1`), and
(installed-target) any dialog window in the health UIDUMP. Rules, allowlists and limits:
[`sse2e/system_alert.py`](sse2e/system_alert.py). `enforce` (the default) makes an alert FAIL and
a blind or unreadable witness UNMEASURED. `report` records `system_alert` in
`timing.json`/`result.json` and prints `SYSTEM-ALERT (...)` without changing the verdict; `off`
arms and judges nothing. A/B, observer and timing runs never arm a reader (`NS_NM_TRACE` and
`NS_NM_QUEUE` are timing observer gates). Why a Notification Manager reader: the 9.2.2 AppleTalk
startup alert (native NVRAM, 2026-11-01) floats in a layer UIDUMP does not list and never becomes
the front window. A run that arms a reader records the overlay, so its `baseline_qualification`
is `non_qualifying` (native-ON runs already were). The supported `newworld-e2e-v0228` profile
supplies the product GMAC card and slirp backend: factory native PRAM selects EtherTalk, and a
machine without that card posts the LocalTalk fallback notification. The v02.27 research parent
keeps its existing hardware.

There are two readers (`--nm-reader`, [#3175](https://github.com/khawkins98/NewSheep/issues/3175)). `queue` arms `NS_NM_QUEUE`, which walks the
guest's Notification Manager queue at guest idle and at the shutdown request and prints the
records still queued there (`[NM-QUEUE] request-record ... alert=1 text="..."`). `trace` arms
`NS_NM_TRACE`, one `[NM-TRACE]` receipt per `_NMInstall`/`_NMRemove`. The trace holds dispatch
observer bit `NM_TRACE`, so every boot that arms it runs with the JIT fast path off
(`[JIT-FASTPATH] state=OFF held=NM_TRACE`, about twice the host instructions); the queue holds no
bit and leaves it `LIVE`. Defaults: `run_installed_target_check.py` uses `queue`;
`run_newworld.py` uses `auto`, which is `queue` on the `*-v0228` profiles (so `make e2e` runs
`LIVE`) and `trace` on the others (the 9.2.1 `newworld-e2e` scene), because the queue reader's
liveness witness, `[NM-QUEUE] identity=verified`, checks the exact `_NMRemove` code of 9.2.2 and
another System scores UNMEASURED. Both runners ask one question, "an alert still posted at the
shutdown request", which is the queue's contents at that moment. A live control on the `make e2e`
lane (2026-11-20, GMAC removed so the guest really posts the AppleTalk alert, both readers armed)
failed with both readers naming the same record, and a default `make e2e` run then passed
`LIVE` with about half the host instructions of the same run on the trace (139 G against 267 G,
n=1 each). What the queue cannot see is a notification
installed and removed again between two idle polls; it was never outstanding at the request, so
neither verdict depends on it, but WP3 stage 1, which counts such transients through POWERDOWN,
keeps the trace and records its run as fast path OFF by design.

Each of these runners, and the packaged install runner, records the boot's exit
`[JIT-FASTPATH]` line under `bootLogReceipts` (`jitFastPathLine`, `jitFastPathState`,
`jitFastPathHeld`) in its JSON (`timing.json` for `make e2e`, `installed-target-check.json`,
`installer-run-evidence.json`, WP3's `result.json`) and prints a stderr line when a run was OFF
([`sse2e/fast_path.py`](sse2e/fast_path.py)).

**The offline suite cannot start a guest.** `tests/conftest.py` sets `NS_E2E_OFFLINE=1`, and
[`sse2e/offline_guard.py`](sse2e/offline_guard.py) then refuses, with an `OFFLINE-GUARD:` error,
any spawn of a real `SheepShaver`, `silicon-sheep`, qemu, `ss-slot-boot.sh`, `ss-reap.sh`,
`sheep boot|baseline|reap` or `make e2e-*` live target. `sse2e/__init__` re-arms it in any child
that imports the harness, so a runner that re-executes itself is covered too. Stubs under
`tmp_path`, the real slot wrapper with a stub `--binary`, and its `--print-resolved`/`--dry-run`
modes still run. Only the conftest sets the switch; live `make e2e-*` targets never see it. It
is a tripwire, not a sandbox: direct `os.exec*` and children that do not import `sse2e` are
outside it. A refused test should stub its launch seam rather than loosen the guard.

**Modifier fidelity (`make e2e-modifier-fidelity`).** Proves the two halves of the
right-hand modifier contract separately, because they fail in different places. The
*producer* half reads the emulator's own `[input] VNC key down ... mac=0x..` trace and
requires right Shift to arrive as `0x7b` while left Shift arrives as `0x38` — this is the
half that fails on the old folded mapping. The *consumer* half has the guest name three
folders (right Shift held / left Shift held / no modifier) and reads the names back off
the **stopped** disk with `hfsutils`, so a pass means Mac OS genuinely honoured the new
code; it guards the regression the fix could introduce, namely emitting a distinct code
the guest ignores. The left-Shift arm is the positive control and the unmodified arm the
negative one: if either misbehaves the run reports **INCONCLUSIVE** rather than passing or
failing on evidence it does not have.

The readback is deliberately structural. An earlier draft compared framebuffer snapshots
and returned a confident PASS on a boot where the keystrokes never reached the Finder at
all — `bench.dsk` auto-launches Speedometer, which keeps the menu bar and the keyboard, so
the "control" it measured was an unrelated control-strip icon. Hence the separate
`finder.dsk` asset, and hence a folder name rather than a pixel count.

**Guest layout fidelity (`make e2e-guest-layout-fidelity`).**
The native console sends physical ADB positions over the owned emulator's
RPC connection. Before boot the runner inspects the actual private clone,
checks the 4 GiB bare HFS volume name, System 8.6 version and installed
KCHR resources, and picks a numeric prefix absent from its root and desktop
folder names. Finder must write `1y` from position `0x10`, `2x` from `0x07`
and `3é` from Option-E followed by E. After a Keyboard control panel and
menu action, the same `0x10` must produce `4z`.

The intended switch is from U.S. to Swiss German. The control panel uses
a custom list without inspectable rows. The runner uses a measured checkbox
offset for this fixture. Installed resources and observed characters do
not uniquely identify the active KCHR. The verdict requires clean shutdown
and the four prefixed folder names in the stopped clone's HFS catalog.
Native captures and ADB diagnostics are supplemental. The version 2 JSON
report labels the two observations `initial_position` and `final_position`.
An explicit VNC request is unmeasured.

The historical `e2e-layout-fidelity` target tested disagreeing keysyms and
physical positions on the RFB wire. The engine VNC server has been removed.
Do not run that target against current builds. The native consumer test cannot
establish QEMU Extended Key Event negotiation or legacy keysym fallback.

**Workload runner (`make e2e-workload`).** Boots the workload boot disk + attaches the apps disk, launches
a real app by Finder type-select, and times its render via the **screenshot perceptual hash** — a
Carbon/fullscreen app has no standard `WindowRecord` while rendering, so the window list can't gate it.
Launch = the app **takes the menu bar** (a region-pHash of the menu-bar strip — classic Mac OS gives it to
the frontmost app); a sustained Finder dialog with the menu bar intact = a **launch failure** (a
missing-library alert emits no signal at all, so the menu bar is the only tell); render-done = the pHash
stabilizes; quit = the pHash converges back to the Finder. The
perf signal is `render_s` (launch→stable) plus the result-frame pHash, appended to
`artifacts/workload-history/history.csv`. Workloads live in `run_workload.py`'s registry (Fractal Carbon
is entry #1); the disks default to `e2e-macos9-workload-boot.dsk` (carries CarbonLib 1.6) + `e2e-apps.dsk`
(override with `NS_E2E_DISK` / `NS_E2E_APPSDISK`). Both are clonefile-copied per run.

**That's the whole setup.** `make e2e-setup` is the friendly front door: it verifies the build, the
Homebrew libs (`sdl3`/`vde`), the venv, and the assets, prints a report with the exact
fix for any gap, and — in a terminal — **offers to symlink ROM/ISO/disk files it finds** (e.g. under
`/Users/Shared/macemu` or `~/Downloads`) into `assets/`. With pnpm and cargo on `PATH` it first
builds the native NVRAM creator the 9.2.2 lanes need (`pnpm install --frozen-lockfile`, then
`make nvram-creator`), and the report's `nvram-creator` line says whether it is present and fresh
([TESTING.md](../../docs/TESTING.md#native-nvram-on-the-ordinary-922-lanes)). The Python venv **auto-installs on first
run** (cached, like `npm install`) — no manual `venv`/`pip`; `make e2e` builds the emulator for you.
`make e2e-clean` removes the venv.

**There is ONE doctor.** `make e2e-setup` is not a separate tool: it runs
`tools/sheep doctor --fix --require e2e`. The old `SheepShaver/e2e/doctor.py` is gone — its unique
content (the venv check, the `e2e/assets/` slots, hfsutils, and the interactive symlink offer) moved
into `tools/sheeplib/readiness_e2e.py` and is now reported by `sheep doctor` for everyone. The
distinction that survived was never "two tools", it is **diagnose vs setup**: `sheep doctor` is
read-only and broad, `--fix` adds the interactive remediation, `--require e2e` decides whether the
harness's own prerequisites gate the exit code.

**Scope tags, and why `sheep doctor` stays exit-0 without the harness.** Findings are tagged with
what they are needed FOR. `[build]` (configured, built, linked dylibs present) is the tree itself
and gates in **both** modes. `[boot]` findings decide `sheep doctor`'s exit code — the question it
has always answered, "can this tree boot". `[e2e]` findings (venv, `e2e/assets/` slots) are reported
in full with their remedy but are **not** fatal there, so a developer who never runs this harness is
not told their tree is broken. `make e2e-setup` passes `--require e2e`, and then they *are* fatal —
here the harness is exactly what you are setting up. This is strictly more information than before:
`sheep doctor` previously could not tell you the harness was unusable at all.

`--require e2e` **narrows** rather than widens. It gates on `[build]` + `[e2e]` and deliberately
**not** on the pinned `assets.toml` boot manifest: the harness never opens those files (it resolves
its own slots via `sse2e.config`), so failing there would block a smoke-test setup on a proprietary
Mac OS ROM it does not use, with a remedy — "extract it from a Power Mac" — the user cannot act on.
Both modes print every failure and its remedy, blocking or not; only the exit code differs.

One thing `--require e2e` **cannot** gate: `gui-session` (warn-level by design because the
GUI-session measurement is deliberately conservative), so the setup verdict names it instead of
claiming the harness is ready.

The build lines (tree configured, binary built, binary fresh, Homebrew dylibs) and the GUI-session
line come from `tools/sheeplib/readiness.py`; the e2e-scoped ones from
`tools/sheeplib/readiness_e2e.py`. `tests/test_readiness_shared.py` (run by `make e2e-test`) fails
if `sheep` starts deriving one of those facts itself, if a second doctor reappears, if `e2e-setup`
stops routing to `sheep doctor`, or if the exit-code model changes. Consequences worth knowing: a
**stale** binary (sources newer than the binary) is a failure, not an inline note; a dylib that is
*linked but missing from disk* blocks while one that simply *isn't linked* is a warning; the
GUI-session and hfsutils lines never block. The **asset** lines
appear twice on purpose — the `[e2e]` ones are this harness's own `e2e/assets/` slots, the `[boot]`
ones are the pinned `tools/assets.toml` manifest. Different files, different questions, so a
difference there is not a disagreement. `appsdisk` / `finderdisk` are opt-in slots (empty legacy
default in `sse2e.config`), so an absent one is a warning, not a blocker.

### Building the emulator (first time)

`make e2e` builds the emulator for you, but a **fresh clone needs a one-time `configure`** first
(`make build-ss` fails on an un-configured tree; `make e2e-setup` detects this and points you here).
From the repo root:

```bash
brew install sdl3 vde hfsutils                       # runtime + harness deps (one time)
cd SheepShaver/src/Unix
NO_CONFIGURE=1 ./autogen.sh                           # regenerate ./configure (first time only)
./configure --enable-sdl-video --enable-sdl-audio --enable-jit \
            --without-gtk --without-x --without-esd --with-vdeplug \
            CPPFLAGS=-I/opt/homebrew/include LDFLAGS=-L/opt/homebrew/lib
```

(SDL3 is the default; add `--with-sdl2` to opt into SDL2.) After configuring once, `make e2e` /
`make build-ss` are incremental — no need to re-run `configure`.

Variants:

```bash
NS_E2E_MEDIUM=disk make e2e     # run the smoke on the writable Mac OS 9 disk instead of the ISO
NS_E2E_RUNS=5 make e2e-bench    # 5 benchmark runs -> a median ± CV% summary (less-noisy trend)
```

<a id="packaged-siliconsheep-legacy-combined-disk-lifecycle"></a>
### Packaged SheepStation legacy combined-disk lifecycle

`make e2e-siliconsheep-combined-compat` retains the historical Mac OS 9.2.2 installation contract.
Like `make e2e-siliconsheep-optical`, it builds a packaged `ui-test` app so the Python
harness can own native console input and captures. The engine still checks the exact peer
PID. The harness writes only the expected optical requests. The CLI authenticates the
dedicated connection, reads responses from the engine and runs the normal drive and
profile operations. This owner handoff is unavailable in shipping builds.

To stop before accepting a license or copying files, run
`make e2e-siliconsheep-combined-compat E2E_SILICONSHEEP_COMBINED_ARGS=--inspect-installer`.
This explicitly requests `legacy-combined-v1` in a temporary VM library, initializes
the blank target through guest UI, powers down and relaunches the installer.

The full journey continues through the standard installer. It then calls SheepStation's production **Mark as Installed** implementation,
boots the persistent target, answers the first-boot Setup Assistant's real quit prompt, inserts the
read-only installer through the production runtime-optical RPC, requires its real guest installer
window, and has Finder eject it before host state is reconciled. The eject boundary captures the
pre-Command-E boot-log offset and `guest_ejects` counter, then requires a new guest-produced
`[ATAPI-MEDIA] guest-ejected` marker, a counter increment, and restoration of the measured guest
desktop before the host eject RPC may run. It then proves
two consecutive authentic Cuda Restarts (`vm-samepid-restarted` / legacy `restarted`) and
finishes with authentic Cuda Power Down.

`make e2e-newworld-restart` drives Finder's real **Special > Restart** command (`--cycles=2`)
as an active same-PID multi-cycle Restart gate on the 9.2.1-era `newworld-e2e` (v02.27) profile
(outside the v02.28 native-NVRAM release gates).

The [v02.28 BootGlobs trace](../../docs/newworld-boot/I3347-SAME-PID-RESTART.md) records the
separate installed Mac OS 9.2.2 same-process diagnostic and its outstanding Power Down result.

The compatibility gate is deliberately fail-closed in two places that previously caused false conclusions:

- It checks the installed System Folder (`System`, `Finder`, `Mac OS ROM`, at least 30 entries, and
  at least 13 Apple Menu Items) with `hfsutils` before and after the p6/p7 reorder. `[SYSV] 0x0922`
  alone cannot distinguish the installer volume from the installed target.
- It runs the binary inside the packaged `.app` with an explicit process-local acceptance API and
  an isolated VM library. This exercises packaged resources and production backend ownership, but
  it does **not** click the Tauri WebView; macOS TCC makes that a separate host-UI boundary. Guest UI
  clicks are real VNC/ADB input, not direct guest-state mutation.

The source ISO hash is checked before and after the journey. The temporary work directory and its
`artifacts/lifecycle.json`, screenshots, UI snapshots, disk listings, and authoritative boot logs
are printed on success or failure. A logged-in macOS GUI session, the `iso-922` asset, `hfsutils`,
and installed SheepStation JavaScript dependencies are required.

### Installed 9.2.2 same-process Restart diagnostic

The supported v02.28 Restart lifecycle resets in-process (same-PID) after Cuda RESET ([#3360](https://github.com/khawkins98/NewSheep/issues/3360), with
native NVRAM persistence since [#3411](https://github.com/khawkins98/NewSheep/issues/3411)). The older `make e2e-newworld-restart` multi-cycle gate uses
the v02.27 `newworld-e2e` profile and stays outside v02.28 native-NVRAM release gates.

The historical `#3347` diagnostic below predated [#3360](https://github.com/khawkins98/NewSheep/issues/3360)'s completion and recorded the earlier warm-entry wall:

For [#3347](https://github.com/khawkins98/NewSheep/issues/3347), an installed universal
Mac OS 9.2.2 private clone ran under `newworld-native-product-v0228`, exact v02.28,
Coherent Memory, guest VM off, 256 MiB, normal JIT and stock WP3. In the control, the first
Finder READY was followed by authentic Cuda RESET and a warm entry with CPU and PML SDR1 both
zero while XLATE and its ISI grant remained armed. The canonical fetch rejected
`0x0020f078` with outcome 6 and reject 4 before a second EmulatorData publication.

The same-process reset now clears the translation admissions, invalidates per-boot translations,
and restores the flat host low-memory mirror for the firmware. The host apertures and the
ROM-family ISI seal stay registered. The next NanoKernel reopens translation after its SDR1
write and re-verifies the shifted low-memory alias. The one-shot `[RESTART-XLATE]` entry row
identifies PID and generation and samples both SDR1 owners. Subsequent `[XLATE] ARMED`,
`[S1-LOWMEM] ACTIVE` and `[ECB-REPUB]` rows identify the real warm publication boundaries.

The repaired arm reached a second EmulatorData publication. A 100-second warm replay with read-only heartbeat sampling entered the
NanoKernel debugger's serial receive loop before second SYSV or Finder READY. A read-only
generation-2 sample identified live ESCC base `0xf3012000` at `KDP-0x900`, the wait on receiver
status at `0xf3012002`, and no character (`r8=0xffffffff`). The guest's saved context names the
MemRetry store at `0x00f15eb8` (`SRR1=0x00005010`, `DSISR=0x42000000`, `DAR=0x38970038`).
The source of that address remains open. Reopen same-process qualification with a capture of the
original fault and the registers at the store attempt, plus two Finder READY witnesses, clean
DSErr and authentic Power Down on one PID. The serial loop is a debugger stop and does not
provide an alternate successful launch route.

### Environment variables

| Variable | Default | Effect | Used by |
|----------|---------|--------|---------|
| `NS_E2E_ROM` / `NS_E2E_ISO` / `NS_E2E_DISK` | resolve via `assets/` then a legacy path | Point at a specific ROM / smoke ISO / benchmark disk without editing tracked files | both |
| `NS_E2E_MEDIUM` | `iso` | `iso` (read-only, default) or `disk` for the **smoke** boot medium | `make e2e` only (the benchmark is always the disk) |
| `NS_E2E_SOUND` | unset (silent) | `1` (exactly) turns guest audio on: rendered prefs and `ss-slot-boot.sh` template runs get `nosound false`. The templates stay `nosound true` so routine runs are silent on a shared host; pair it with `SDL_AUDIODRIVER=disk` or `dummy` for a silent sound-on run | every template-rendered e2e run and slot-wrapper boot |
| `NS_E2E_RUNS` | `1` | Run the benchmark N times and print a median ± per-metric CV% batch summary | `make e2e-bench` |
| `NS_E2E_SHUTDOWN_TIMEOUT` | `60` | Seconds to wait for the post-benchmark shutdown before force-killing (raise it to watch a stuck shutdown on screen) | `make e2e-bench` |
| `NS_UI_DUMP_DIR` | unset (feature off) | Enables on-demand guest UI introspection. When set to a directory, the emulator's idle hook services a request file (`ns_ui.req`) and writes a Backend-A window-list snapshot (`ns_ui.A.json`) + a nonce-stamped `ns_ui.done` sentinel. Consumed by `sse2e/uidump.py`. **Canonical reference:** `SheepShaver/docs/UI-INTROSPECTION.md`. Try it: `.venv/bin/python run_uidump_smoke.py`. | both |

A smoke run is ~1 min (boot ~5 s, shutdown flush ~20–30 s). The SDL window appears on your screen; watch that to follow a run live. The engine-side VNC server was removed (#173), so nothing listens on the per-run port (5960–5999) that the runner still reserves and prints as `[e2e] VNC on port N`; `NS_E2E_VNCPORT` and `NS_E2E_FIXED_VNCPORT=1` only choose that reserved number. Every run, **PASS included**, keeps its
merged emulator log at `artifacts/emulator.log` ([#1938](https://github.com/khawkins98/NewSheep/issues/1938)). An armed pass (`NS_GUEST_CLOCK`,
`NS_VIRT_TICK`, ...) can prove its arming and exit receipts only from its own log, and before this a
passing `make e2e` kept none. The file is bounded at 8 MiB (`sse2e/runner.py`
`RETAINED_LOG_MAX_BYTES`). Over the bound it keeps the head, where the arming receipts are, and
the tail, where the exit receipts are, around a single `[E2E-LOG] TRUNCATED: ... bytes omitted` line. A
file without that line is the whole log. The previous run's copy is deleted before launch, so a
run that dies early cannot leave a stale log behind. On failure, `artifacts/fail.log` (the whole
log, as before) + any screenshots are written; `make e2e-bench` also writes `artifacts/benchmark-result.png` (PR/CPU) and
`artifacts/benchmark-emulator.log`.

### Offline unit tests (no boot, no assets)

```bash
make e2e-test          # from SheepShaver/ — includes packaged event/isolation contracts
```

These run anywhere (CI included) — they exercise the signal parsing, teardown, and prefs logic with
fixtures, no emulator required.

---

## What's checked in vs. system-specific

- **In the repo:** the prefs config template (`config/test.prefs.template`), all harness code, the
  unit tests. The config pins `screen win/800/600`, `idlewait true` (required — it installs the
  `SynchIdleTime` patch that fires the boot-ready signal), VNC on, and `nogui` (no settings
  dialog; it does not hide the SDL window, see [Hiding the emulator window](#hiding-the-emulator-window)).
- **System-specific (env-resolved):** ROM + disk paths only. Set `NS_E2E_ROM` / `NS_E2E_DISK` to
  point at your assets without editing any tracked file.

---

## Troubleshooting

- **`boot timed out (no [BOOT] idle …)`** — the guest never reached the idle Finder desktop. Check
  `artifacts/fail.log`; the disk may be non-bootable (a blank disk gives the "?" icon and this
  message — that's the correct failure), or `idlewait` got turned off in the config.
- **`boot blocked on dialog (frontApp=… modal=…)`** — the guest idled on a modal dialog instead of
  the desktop. The default **read-only ISO can't trigger this** (no disk-repair prompt — a CD is
  never dirty). It can only occur on the disk-boot path with a dirty master; re-create that master
  from a clean, cleanly-shut-down install.
- **`shutdown timed out`** — the guest didn't shut down after the `SIGUSR1` hook fired. Check the
  log for the `[BOOT] host shutdown requested … Power key … Return` lines (the in-emulator
  sequence) and `Shutdown complete.`. The hook needs an OS whose power key raises the Shut Down
  dialog (verified on 8.6 + 9.0.4); a very different System might need the dialog-confirm key
  adjusted in `emul_op.cpp` (`e2e_check_host_shutdown`).
- **Two instances / port in use** — launch through `tools/ss-slot-boot.sh` so each run owns an
  isolated slot and exact PID. If a stale slot remains, use `tools/ss-reap.sh` to reap only that
  slot's recorded process. Never use `pkill`/`killall`: it can destroy an unrelated checkout,
  benchmark, installation, or interactive session.
- **Nothing happens / SDL error** — you're likely not in a logged-in GUI session (see Prerequisite 1).
- **`release baseline requires a clean source worktree; this run is non-qualifying`** — a release
  baseline (for example `make e2e-newworld`) runs `git status --porcelain --untracked-files=normal`
  and treats **any** output as dirty (`tools/sheeplib/baseline.py`, `require_clean_worktree`).
  One untracked scratch note in the checkout is enough to make the run INCONCLUSIVE. This is by
  design: the manifest has to name the exact source that was built. Move the stray file out of the
  checkout, or run from a clean worktree, rather than looking for a bypass.
- **An agent's backgrounded runner dies mid-run with no exit code** — a bare `nohup RUNNER &` from
  an agent's shell tool keeps the tool's stdout pipe open. The tool then waits for EOF, hits its own
  timeout and kills the process group, taking the runner down with it and orphaning the emulator.
  Detach the runner's stdio completely, record its exit status yourself, and poll with short
  read-only calls:
  ```sh
  ( nohup .venv/bin/python run_newworld.py > run.log 2>&1 </dev/null; echo "EXIT_CODE=$?" > run.exit ) >/dev/null 2>&1 &
  ```
  The runner still owns its slot, lease and cleanup; never reap it by process name.

<a id="running-gates-in-parallel-across-slots"></a>
### Running gates in parallel across slots (per-run disk isolation)

**You do NOT need to hand-serialize the writable-volumes / hle-disk / rust-client / disk-repair
gates on shared images anymore.** These gates now isolate their disks per run, so several can run at
once in different boot slots.

- `make e2e-writable-volumes` (`run_writable_volumes.py`), `make e2e-hle-disk`
  (`run_hle_disk.py`), and `run_volume_rust_client.py` each allocate a **unique per-run artifact
  directory** under a stable root (`/tmp/e2e-writable-volumes`, `/tmp/e2e-hle-disk`,
  `/tmp/e2e-volume-rust-client`) via `sse2e.disk.allocate_artifact_dir()`. That per-run dir holds
  the run's HFS fixtures **and** its `system.dsk` — an APFS clone (`cp -c`) of the read-only golden
  (`/Users/Shared/macemu/macos922-import-source.dsk`). Two runs therefore only ever **read** the
  same golden; each **writes** to its own clone.
- `run_disk_repair.py` allocates both dirty-disk A/B images and its rendered prefs in a unique
  directory under `/tmp/e2e-disk-repair`. A passing run removes that directory; a failed run or
  `NS_E2E_KEEP_ARTIFACTS=1` retains it, and later runs prune sentinel-owned directories older than
  six hours. Concurrent invocations never unlink, copy over, or boot one another's images.
- The boot-slot system (`ss-slot-boot.sh`) already isolates the emulator side per slot: prefs,
  NVRAM (`HOME=<rundir>`), the retired `vncport` number (`5900+N`; no server listens since #173), the RPC socket (per-PID), and `boot.log`.
  Per-run artifact dirs are the **disk/fixture** half of that same isolation — the last shared path
  that forced gate-level serialization. Native HFS staging serializes only its process-global
  cache keys build once behind a per-key lock, and `hdiutil` serializes its process-global
  attach/copy/detach ownership interval, so cold-cache builders cannot detach one another's
  image or duplicate the same build. If detach reports the measured `Resource busy` case after
  copying, staging unmounts/ejects only its persisted exact device; every other error stays
  fail-closed.
  In the guest, the [#332](https://github.com/khawkins98/NewSheep/issues/332) automount retry also stays quiet while the host-write
  window owns a drive; it cannot publish a stale `diskEvt` before re-presentation. RPC-owned
  arrivals issue `PBMountVol` at the idle seam, so the guest File Manager creates and validates
  the VCB without relying on a foreground event loop to consume a posted notification. With these
  layers, default concurrent gates can stage and write independently. Each gate still owns its
  verdict: unrelated host-load or guest-timing failures do not become passes. Ordinary `sheep boot`
  calls queue in `/tmp/ns-boot-flock` (default `NS_BOOT_SHARED_MAX=6`), and the 16-slot ceiling
  (`ss-slot-boot.sh` slots `0..15`) bounds concurrent unqueued slot launches (a 17th fails
  immediately with `no free slot`).
- **Why serialization used to be necessary:** the old code `rmtree()`'d ONE fixed artifact dir at
  startup, so a second run in another slot destroyed the first run's live `system.dsk` mid-boot.
  That is fixed; the invariant is proven hermetically (no live boot) in `tests/test_run_isolation.py`.

**Cleanup (we just recovered from a 487 GB `/tmp` blowup — take this seriously):**
- On a **PASS**, the gate deletes its per-run dir (including the multi-GB `system.dsk` clone).
- On any **non-PASS** verdict — or when `NS_E2E_KEEP_ARTIFACTS=1` — the dir is **kept** so the
  failure's logs/`result.json` survive for diagnosis.
- Belt-and-suspenders for crashes/kills that skip the on-exit cleanup: each gate runs an **age
  reaper** (`sse2e.disk.prune_orphan_artifact_dirs`, 6 h) over the stable root at startup, sweeping
  orphaned run dirs before adding its own.
- Pin an exact directory with `--artifact-dir <path>` for a single stable location (legacy
  behaviour: the path is wiped at start and **never** auto-cleaned). Omit it to get the per-run
  isolation above; set `--artifact-root <dir>` to relocate the stable parent.
- `--stage-cache-dir <path>` is a diagnostic override: give simultaneous gates the same empty
  directory to exercise the cold-cache builder without altering the user's normal cache.
- A pinned `--artifact-dir` is a **single location and NOT parallel-safe**: two concurrent runs
  pinning the same dir will wipe each other. Use the default per-run allocation (omit
  `--artifact-dir`) whenever you want to run gates in parallel across slots.

### Running a probe boot (an investigation run, not a gate)

Four things cost real time when driving `run_ati_video.py` / `run_newworld.py` by hand for a
measurement rather than a pass/fail:

- **Use the harness venv.** `e2e/.venv/bin/python3 e2e/run_ati_video.py …`. Plain `python3` dies
  with `ModuleNotFoundError` for the harness dependencies (`PIL`, `imagehash`, `machfs`, etc.)
  before anything boots (`shm` / `RpcConsole` is the default transport; `vncdotool` is retired).
- **`--env` is a REPEATED flag here** (`--env A=1 --env B=2`). Both `sheep boot` and
  `ss-slot-boot.sh` take repeatable `--env K=V` (`ss-slot-boot.sh` deprecates legacy
  space-separated `--env 'A=1 B=2'` with a warning, and `sheep` refuses whitespace-separated
  multi-var strings). Both harnesses reject a whitespace-bearing value rather than booting
  a wrong config, and zsh also will not word-split an unquoted `$e`, so building the flags in a
  shell variable still passes them as one argument.
- **Probe output is NOT on stdout.** stdout carries the sweep line only; everything else lands in
  the run log. Find the run by parsing the launcher's own line, never by recency —
  `/tmp/ss-slots/` is shared across agents and `ls -td | head -1` has repeatedly grabbed another
  agent's boot:

      R=$(grep -oE '/tmp/ss-slots/slot[0-9]+/runs/[0-9.-]+' out.txt | tail -1)
      grep -hE 'CURSOR-DEV|CURSOR-LM|T68K-PC' $R/*

- **Never run two probe arms in parallel *on one shared ATA image*.** Slots isolate
  prefs/logs/NVRAM but **not** an ATA image you point both arms at via `NS_E2E_DISK` — that is a
  different situation from the writable-volumes/hle-disk/rust-client gates above, which each clone
  their own per-run `system.dsk` and *are* parallel-safe. For a manual A/B on one image, a loser
  that never reaches the desktop still prints a full, confident summary from a sweep that never
  fired. Confirm the sweep landed (`events=…`) before believing any arm.

Also: `make build-ss` first. `src/Unix` has tracked header dependencies since 959d3b6c5
(`-MMD -MP` plus `-include $(OBJ_DIR)/*.d`), so a header-only edit does rebuild its includers,
but only after a build has produced the `.d` files; an `obj/` built before that commit needs one
clean build. Check with `make -n -W ../include/<header>.h all` from `src/Unix`. And note that an ATI **control** arm (`--env NS_M18_DEV_ATI=0`)
exits non-zero on the ATI-identity checks by design; its exit code is not a signal, the probe lines
are.

---

## Status & roadmap

This document records shipped gates, not a backlog. Current work is ranked by
GitHub priority labels; measured performance results
live in [`docs/planning/PERF-EVIDENCE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/PERF-EVIDENCE.md). Add a future gate
here only when its executable target and bounded proof contract exist.


## Native ATI window resize

`make -C SheepShaver e2e-webview-standard-resize` exercises the same explicit choice/current-mode
no-op and four-switch Console journey using Standard Display. It persists adapter=default and
Follow On before starting, and refuses an ATI-owned arm; its outcome is independent of ATI
acceptance. This names the Default Display transaction boundary rather than treating a broader
catalogue as proof of successful switching.

`make -C SheepShaver e2e-webview-ati-resize` builds the UI-test app, imports an isolated installed
9.2.2 source, qualifies Finder, then selects Rage128Ps and Follow Window Size through Configuration.
The shared Console interaction body requires four real native window resizes to change the
intrinsic framebuffer, complete 1:1 canvas geometry, guest input reactions and authentic shutdown.
Each resize waits for its own successful Display Manager End, then compares the actual WebView
screenshot against a fresh opaque framebuffer export, including every outer edge. Gray transition
desktops and a correct off-screen canvas alone cannot pass that presentation check.
A fixed framebuffer that merely scales cannot pass. `WEBVIEW_VARIATION_ARGS="--source /path/to/922.dsk
--work /absolute/new/directory"` selects explicit private inputs/output. R100 is outside this arm.
The mode policy additionally rejects invalid timing placeholders, malformed VPBlocks and unsupported
pixel layouts in `test_native_display_modes.py`. See the [transaction evidence](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I2825-ATI-HOST-MODE-SWITCH.md).


The private-TIFF Photoshop discard path explicitly requests authentic static dialog
text within its original20-second close deadline. A click requires a fresh qualified
Photoshop snapshot, same-nonce complete GetDialogItemText receipt, visible in-dialog
text rectangles and live enabled Save/Cancel/discard buttons. Supported text is one
complete exact fixture save question, or the measured two-item form: complete
`Save changes to the Adobe Photoshop document` followed by the complete quoted exact
filename plus ` before closing?`, in adjacent contiguous16-pixel lines with the same
left edge. This inserts one separator outside the quoted operand; it never collapses
filename whitespace or joins fragments inside a name. Extra/missing/hidden text,
unknown questions, wrong owners or incomplete API receipts cannot authorize No.
A prompt refusal can retain a bounded PNG without changing its cause. A subsequent
fresh qualified document-absence/no-blocking-modal observation remains independently
required; absence without a prompt is a separate path. No deadline, filter/math
judge, settings sampling or rendering qualification is expanded by this capability.
