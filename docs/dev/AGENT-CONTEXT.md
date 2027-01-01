# Agent context pack

Use this for stable machine-layer orientation and tool routing, not campaign chronology.
For current work, see [Starting a session](../../AGENTS.md#1-starting-a-session). If facts change with
progress, update the owning issue or evidence document instead.

The binding workflow is [`../CONTRIBUTING.md`](../../CONTRIBUTING.md#required-pr-protocol), and the
formal verdict vocabulary is [`HOW-WE-WORK.md`](HOW-WE-WORK.md).

Create worktrees **outside** the repository, never move another agent's checkout, and search with
`git grep` ([CONTRIBUTING](../../CONTRIBUTING.md#branches-commits-and-pull-requests)).

## First moves at any boot wall

Do these before proposing a cause:

1. **Search the address index and archive.** Start with
   [`newworld-boot/ADDRESS-CODEX.md`](../newworld-boot/ADDRESS-CODEX.md), then search the private
   archive's [`docs/archive/`](https://github.com/khawkins98/NewSheep/tree/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive) (not in this repository) and the active evidence document for the address or term.
2. **Diff the trajectory against QEMU.** Use `SheepShaver/tools/diagnostics/ss-trajdiff.py` with the current
   landmark manifest. Let the earliest measured divergence name the question; do not infer a root
   from a park PC, SysError, HOT-PC, or `program_max` sink.
3. **Measure the decision observable.** Inspect the value at the consumer and its authentic
   producer. A downstream symptom may be real and still be off the blocked task's critical path.
4. **Re-measurement rule:** re-measure the blocked task's *actual* wait each round. Build fresh
   first -- a stale binary is not evidence. See [`HOW-WE-WORK.md`](HOW-WE-WORK.md).
5. **Authentic-execution rule:** separate the authentic run from the harness before drilling; the
   scaffolding can manufacture the wall. See [`HOW-WE-WORK.md`](HOW-WE-WORK.md).
6. **Check the recipe matches the medium.** An installed 9.2.2 disk boots with
   `sheep boot --system <disk>`; the judged install-then-boot check is
   `make -C SheepShaver e2e-installed-target SYSTEM=<disk>` ([TESTING](../TESTING.md#install-from-the-iso-then-boot-the-installed-disk)).
   Never reuse a rig copied from `/Users/Shared/macemu/dumps`: those name the 9.2.1-era
   `heavy-ata-aim-addbus`, which hangs or fails VM on 9.2.2 and is now refused ([#2642](https://github.com/khawkins98/NewSheep/issues/2642)).
7. **State the epistemic boundary.** Mark claims VERIFIED, SUSPECTED, or INCONCLUSIVE; record positive
   controls, what did not happen, oracle limitations, and a no-forge line.

## Build and boot discipline

### Freshness and profiles

- Build before live testing. `SheepShaver/src/Unix/SheepShaver` is generated and may be older than
  the checked-out source. From the **repository root**, use `make -C SheepShaver build-ss`
  after configuring this worktree with the [Getting Started configure block](../GETTING-STARTED.md#configure-and-build).
  `build-ss` builds the emulator; `build` additionally builds the ROM harness.
- Prefer `SheepShaver/tools/sheep boot --profile <name>`; it checks freshness and declared assets,
  makes a private writable disk copy, and delegates to the slot launcher. `sheep doctor` reports
  readiness, and `sheep profiles` is the authoritative profile list.
- Inspect a profile without booting with
  `ss-slot-boot.sh --print-resolved --profile <name>`. Do not trust a profile name copied from an old
  issue or document.
- **Supported Finder journey (Mac OS 9.2.2, v02.28 ROM, Coherent Memory, guest-controlled VM):** a bare
  `sheep boot` attaches the pinned `iso-922` installer and selects
  `newworld-native-product-v0228`. For a diagnostic with overlays, name the profile and the medium:
  `sheep boot --profile newworld-native-product-v0228 --optical <iso-922 path> --env NAME=value`
  (one `NAME=value` per `--env`; repeat the flag, since `sheep` refuses a multi-assignment string), or
  `sheep boot --profile newworld-native-product-v0228 --system <installed 9.2.2 disk>` (add
  `--gui` for a window). The installed-disk runner `e2e/run_installed_target_check.py --system`
  selects the same profile. Add overlays after the profile (`--optical`/`--system` with `--env` but
  no `--profile` is refused). **Prove the arm in band** before
  using a result: the final `[ARCHITECTURE] architecture=coherent source=default rom=v02.28 vm=on ...`
  line, `[VM-STATE] policy=guest-controlled source=default(scope=exact-v02.28/coherent/<N>MiB)` and
  `[SYSV] osVersion=0x0922` must all be in `boot.log`. Match the final line in full: every
  boot, the wrong arm included, first prints `[ARCHITECTURE] SELECTING architecture=coherent
  source=default`, so `architecture=coherent` alone proves nothing. `vm=on` names the policy, not
  whether the guest then started VM: an installer CD or a disk whose Memory control panel says off
  still runs the Coherent VM-on regime with VM off. `[VM-STATE] state=` (printed when ptch 420
  loads) and `[XLATE] VM-SHADOW DECLINED` (Coherent's witness that the guest started VM) say what
  the guest did; `SheepShaver/e2e/sse2e/vm_policy.py` reads both.
- **Guest Virtual Memory policy ([#3451](https://github.com/khawkins98/NewSheep/issues/3451)).** With `NS_M18_GUEST_VM_OFF` unset (or empty), the guest
  decides (StartVM unmodified; no saved record means VM on) exactly where Coherent VM-on is
  admitted: NewWorld, exact v02.28, Coherent Memory, base-zero 128/256/512/768 MiB and the WP3-K Stage 6
  prerequisites. Everywhere else (64 MiB, 1024 MiB, v02.27, v02.13/v02.21, OldWorld, New Classic) the
  default is *hybrid*: an ON request is declined through StartVM's own `vmOffErr` exit with a
  `[VM-STATE] decision=declined` receipt. `=0` forces guest-controlled and any other value forces
  hybrid. Timing, A/B and baselined lanes pin `NS_M18_GUEST_VM_OFF=1` so they stay comparable with
  pre-[#3451](https://github.com/khawkins98/NewSheep/issues/3451) baselines; name the pin in any claim. **Routed Memory is retired** ([#2871](https://github.com/khawkins98/NewSheep/issues/2871) Phase C:
  [#3501](https://github.com/khawkins98/NewSheep/issues/3501), [#3506](https://github.com/khawkins98/NewSheep/issues/3506), [#3509](https://github.com/khawkins98/NewSheep/issues/3509), [#3510](https://github.com/khawkins98/NewSheep/issues/3510)): Coherent Memory (`coherent`) is the sole active NewWorld memory
  architecture (`newclassic` is experimental, [#2851](https://github.com/khawkins98/NewSheep/issues/2851)), `NS_ARCHITECTURE=routed` is never a live
  fallback (it logs `[ARCHITECTURE] REFUSED value 'routed' from ... (accepted: coherent, newclassic) -- treated as unset`
  and falls back to `coherent`), and `NS_M18_COHERENT_VM_ON` has been removed (use
  `NS_M18_GUEST_VM_OFF=1` if hybrid VM-off is needed).
- **Custom inputs without `--profile` are refused ([#2939](https://github.com/khawkins98/NewSheep/issues/2939)).** `sheep boot --env ...` (or `--target`
  or `--exchange` alone, forwarded emulator options, or ROM/medium selector variables) with no
  `--profile` and no medium used to run `heavy-finder` (9.2.1 disk, v02.27 ROM, pre-Phase-C Routed Memory;
  now Coherent VM-off best-effort)
  behind a stderr note, and `BOOT-VERDICT: PASS` could appear on the wrong arm (its own
  expectations are `[SYSV] osVersion=0x0921` and `[READY]`). Two runs on 2026-11-12 went this way
  and were VOID. Now both `boot` and `preflight` exit 2 with a one-line error naming
  `--profile newworld-native-product-v0228 --optical <iso-922 path>`; `--profile heavy-finder`
  stays available when you mean the 9.2.1 rig. Bare `sheep boot` is unchanged. Still check
  `rom=v02.28` and `osVersion=0x0922` in `boot.log`.
- Advanced, v02.27-era rigs: `--profile heavy-baseline` is the pre-disk NK/68k diagnostic
  control and `--profile heavy-finder` is the 9.2.1 HEAVY Finder rig
  ([HEAVY-BOOT-GUIDE](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/HEAVY-BOOT-GUIDE.md)). Name them only when the claim is
  about that pairing ([BOOT-PAIRING-MATRIX](../newworld-boot/BOOT-PAIRING-MATRIX.md)).
- `ss-slot-boot.sh --env`, `sheep boot --env`, and the Python E2E runners all accept repeatable
  `--env A=1 --env B=2` (`#98 5D`), one assignment each (values with spaces stay intact without
  word-splitting). `ss-slot-boot.sh` emits a deprecation warning for legacy space-separated
  multi-var `--env 'A=1 B=2'` while `sheep boot` and `--setenv` refuse it.

### Shared-host safety

[CONTRIBUTING](../../CONTRIBUTING.md#shared-machine-boot-safety) is binding policy and
[`README-slots.md`](../../SheepShaver/tools/README-slots.md) owns the mechanics. Admission is chosen by
the claim ([HOW-WE-WORK "Boots"](HOW-WE-WORK.md#boots)): functional runs record load, timing claims
need the quiet-host gate. Only authentic `timescale=1` runs support VERIFIED timing or ordering claims.

**Hypervisor.framework binaries can panic the host.** Epicycle builds panicked this Mac five times
in 2026-11 (SPTM illegal-mapping-type: three at the 68k arena exec alias, two on stage-2 ROM pages,
one symbolicated inside `hv_vcpu_run`), and the root cause on the shipping
kernel is unknown. Treat no HVF binary (an Epicycle branch build or a `tools/experimental/ppc-hvf-*`
stand) as host-safe: run one only with the maintainer's explicit approval for that run, one at a
time, with no automatic retry, and preserve any panic report before anything else. Recovery steps
and the journal requirement are in the archived
[panic-recovery doc](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/epicycle/2026-11-04-panic-recovery.md);
history in [Epicycle history and decision](../planning/EPICYCLE-DECISION.md).

## Address and execution facts

- **Name the address space.** ROM, guest virtual, guest physical, low-memory, KDP-relative, and host
  NATMEM values are not interchangeable. Use `<repo-root>/tools/addr.py` and
  `<repo-root>/tools/kdp-layout.py` instead of mental base arithmetic.
- **NewWorld RAM defaults to 256 MiB.** The closed source-admission set is
  64/128/256/512/768/1024 MiB; nondefault sizes require exact v02.28, real Trampoline,
  effective Coherent/XLATE and default staging/claim policy; guest VM-on is admitted at
  128/256/512/768 MiB only (64 and 1024 MiB stay VM off). The app's rules are in
  [`ram_policy.rs`](../../SheepStation/core/src/ram_policy.rs) and the engine's in
  [`newworld_ram_capacity.h`](../../SheepShaver/src/include/newworld_ram_capacity.h). A common
  producer-grounded model derives reserves; source admission is not acceptance.
  Original-kernel geometry/health passed at 128/64 MiB, with declared 64 MiB/16 MiB
  target-span integrity under separately pinned v2/v3 probes. Native 128 MiB Restart,
  cold launch and shutdown passed. Revised native 64 MiB runtime records the complete
  three-generation Restart/cold/two-shutdown journey after a retained failed wave.
  Independent `native-64-actual-audit.md` GO accepts that bounded journey; it does
  not upgrade the failed first wave or establish general product/reliability claims.
  The older `NewWorldPhysicalGeometryFor` is still 256-only: it describes a legacy
  packed alias, not the real Trampoline's guest-owned PageMap. Do not extrapolate
  that alias to nondefault sizes. Exact scope and artifact versions:
  [period RAM qualification](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/2026-11-17-PERIOD-RAM.md);
  [retained 512 MiB record](../../tools/experimental/newworld-ram512/README.md).
- **Heap addresses are not portable identities.** QEMU and SheepShaver can place the same logical
  object at different addresses — compare content, type, ownership, and producer; only ROM locations and literal zero are normally portable.
- **The 68k `r24` trace is a fetch pointer, not a per-instruction PC** — a sample can land on any
  fetch position, including the leader itself on a taken branch. Do not subtract a fixed offset
  (`leader = sample - 2` manufactured a false divergence); canonicalize with `ss-r24-leaders.py`
  instead, which reconstructs the leader from ROM bytes and control flow, not arithmetic.
- **An address does not name the 68k engine that runs it.** The ROM ships an interpreter *and* a
  dynamic recompiler, whose inline endpoints no fixed-ROM address hook can see. Classify with
  `classify-probe-target.py` and read the archived analysis [`archive/2026-11/planning/newsheep/2026-08-22-1086-two-68k-engines.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-22-1086-two-68k-engines.md)
  before designing any address-based 68k instrument.
- **NewWorld has a live relocated KDP.** Do not apply the forge/paravirtual KDP base or later-ROM
  field names to an exact-family run. Read `SPRG0` and resolve the admitted ROM family before
  interpreting a KDP/EWA cell.
- **JIT probes observe different boundaries.** Block-entry probes cannot see a value created in the
  middle of a compiled block. Use `NS_JIT_INTERP_RANGE` plus an instruction-level trace, or a probe
  explicitly documented as seeing both decode and JIT paths.
- **A64 NZCV and register allocation are shared state.** Load all guest sources before allocating a
  destination, materialize lazy state before eviction or block exit, and consume carry/overflow
  before another flag-setting instruction. The JIT checklist is in
  [`../SheepShaver/jit-test/README.md`](../../SheepShaver/jit-test/README.md).
- **AltiVec storage is `ev_mixed`.** Bytes are reversed within each 32-bit word; lane-dependent
  operations need explicit remapping and byte-asymmetric tests.
- **`v02.28` runs G4 (`0x000c0000`) by default; `NS_CPU_MODEL=g3` forces scalar G3.** Setting
  env-only `NS_CPU_MODEL=g3` forces `/cpus/PowerPC,750@0` (`0x00080000`, `#3626`) for scalar G3
  diagnostics; the `altivec` pref only controls OldWorld `'ppcf'` injection (`v02.28` derives
  `'ppcf'` directly from the ROM/device-tree CPU node).
- **68k emulator R0 remains zero.** Trap and callout hooks must preserve that invariant.
- **There is no guest-paced clock by default.** `g_virt_clock` derives from host `SYSTEM_CLOCK`
  × `NS_TIME_SCALE`, and TB, DEC, VIA ticks, `EventScheduler` deadlines, `Microseconds`, the 60 Hz
  tick and the HLE Time Manager all derive from it. Since [#2073](https://github.com/khawkins98/NewSheep/issues/2073) an unset `NS_GUEST_CLOCK` runs
  `clamp`: still wall time, but whole-process freezes are clipped to a bounded step
  (`GuestClockResolveMode`, `SheepShaver/src/include/guest_clock.h`; `NS_GUEST_CLOCK=host` opts
  out, and an armed `NS_VIRT_TICK`/`NS_VIRT_TB` resolves to `host`). So two runs of one binary on a
  quiet host need not execute the same instruction stream, and "virtual clock" in older docs means
  one scaled host clock. `=cpu`/`=work` ([#1981](https://github.com/khawkins98/NewSheep/issues/1981)/[#1995](https://github.com/khawkins98/NewSheep/issues/1995)) were superseded by the clamp. Switches,
  precedence and status: [`ARCHITECTURE.md` "Guest time"](../ARCHITECTURE.md#guest-time); determinism
  tooling: [`TESTING.md`](../TESTING.md#run-to-run-determinism-runs-the-input-pin-set-1938-stage-0).
- **`NS_USE_JIT=0` is not one clean interpreter lane.** It gates only the `goto skip_jit`
  cached decode-block interpreter; `do_interpret` is a separate lane with a different poll
  granularity. On VM-on runs, post-publish non-arena PCs still route to the instruction JIT, which
  prints `[GUEST-IJIT] FATAL route requested while NS_USE_JIT=0` and aborts. Since [#3451](https://github.com/khawkins98/NewSheep/issues/3451) a default
  in-scope boot of a disk that asks for VM is such a run, so an interpreter control on 9.2.2 must
  also pin `NS_M18_GUEST_VM_OFF=1`. Do not design a VM-on
  control around it ([#1938 review](https://github.com/khawkins98/NewSheep/issues/1938#issuecomment-5796024837)).
  **Historical VM-off blocker (2026-10-03):** an unbridged depth-1 `fe73` EmulOp caused
  dsLineFErr (DSErrCode `000a`) and the `0x500047ae` SysError spin
  ([#2336](https://github.com/khawkins98/NewSheep/issues/2336)). Merged
  [#2345](https://github.com/khawkins98/NewSheep/pull/2345) repaired that bridge: its ROM 9.0.1
  v02.27 × VM off × 9.2.1 ISO arm reached Finder in two interpreter runs, but both lifecycle
  checks failed Ticks ownership. This does not establish general interpreter boot/lifecycle
  acceptance or remove the VM-on fail-stop above. `NS_DR_R24_RING` printed nothing in that
  lane; use `NS_INTERP_PCHIST`.
- **DR and arena JIT blocks skip the block-entry interrupt poll.** Blocks in ROM+0x460000..0x500000
  and `[0x68000000,0x68100000)` omit `emit_entry_spcflags_poll` so a poll cannot split a 68k
  instruction. They still chain directly to each other in any direction, so a loop of them delivers no
  interrupt until it exits ([#1952](https://github.com/khawkins98/NewSheep/issues/1952)). That risk is
  accepted in [#2289](https://github.com/khawkins98/NewSheep/issues/2289);
  `NS_JIT_SKIPPOLL_SELF_CHAIN_REFUSE=1` refuses the loop-closing edges if you suspect starvation.

## Observation tools and blind spots

The tool index is [`../SheepShaver/tools/README.md`](../../SheepShaver/tools/README.md).
Look up environment instruments in
[`DIAGNOSTIC-INDEX.md`](../../SheepShaver/docs/DIAGNOSTIC-INDEX.md), then follow the
entry's source and owning evidence/reference links. Detailed recipes also live in
[`DIAGNOSTICS.md`](../../SheepShaver/docs/DIAGNOSTICS.md); it is not an exhaustive list
of environment controls. Check these routes before adding a new probe.

| Question | Start with | Important limit |
|---|---|---|
| Where do Sheep and QEMU first diverge? | `ss-trajdiff.py` | The ladder may be stale or lack the relevant producer; report UNDETERMINED honestly. |
| Did an exact PPC/NanoKernel instruction run? | `NS_M18_DECODE_TRACE` | Require its liveness summary; silence without a live anchor is unmeasured. |
| Did an exact 68k instruction run? | `NS_PROBE_68K` or the r24 stream | PPC PC probes are blind to the emulated 68k PC; account for r24 prefetch. |
| Which compiled guest blocks dominate? | `NS_JIT_PROFILE` | Profile overhead and observation boundaries must be excluded from timing claims. |
| What changed in guest memory? | exact write watch/ring documented for that range | A final value does not identify its writer; establish [data-access lane coverage](../../SheepShaver/docs/DIAGNOSTICS.md#guest-data-access-observation-lanes), a phase-local positive control and bounded ownership. |
| What UI owns the guest? | `RPC_METHOD_UI_SNAPSHOT` (`foreground-v1`/`census-v1`/`dialogText`, `#3603`, with VM-aware `$0AF0` full-census reads via `ns_hle_guest_span_access`, `#3628`) plus nonce-paired UI dump and `CONSOLE_FRAME` SHM capture (`RpcConsole`, `#156`) | READY, a browser event, or an old dump cannot identify the front application. |
| Did VDE traffic recover end to end? | `make test-vde-guest-recovery` | QEMU does not own this libvdeplug lifecycle; require pre/post guest frames and the controlled inbound driver-return trace. |
| Did configuration differ? | `CONFIG-FP resolved=...` | Raw environment presence is not resolved policy state. |
| Is the guest in the ROM debugger (MicroBug)? | v02.28 MicroBug signature: last PC `50004e0x`, `HOT-68K a2=50004de8 a4=a6=00000c84`, `$BFF`/`$C2C` bit `0x80`, plus a screenshot of the `>` box ([#2502](https://github.com/khawkins98/NewSheep/issues/2502#issuecomment-6269610109)) | MicroBug runs `clr.w $AF0` on entry, so `DSErrCode` reads `0000` and an error-code check reports "no error" during the hang. A stalled guest with `$AF0 = 0000` is not evidence of health. A host Power key with Command held in the guest KeyMap reaches MicroBug through the Cmd-Power NMI (VERIFIED by a matched pair, 2026-10-19). |

Negative claims require a positive liveness control in the same run. A counter of zero is meaningful
only if the instrument proves that its observation boundary executed.

### Trying things in a live guest

| You want to | Use |
|---|---|
| Look at something, reproduce a report, find out how the guest behaves | `SheepStation/tools/mcp_guest.py`: no script to write; look, act, look again |
| Prove it, or check it again later | an `e2e/run_*.py` runner, which owns the disk, the evidence and the verdict |

`start` copies `disk-bench-clean` (or `--system DISK`), boots it hidden through the normal slot, and says
when the Finder is up, or prints the end of its logs if that never happened. `call` alone lists the
tools with their arguments; `call capture_frame` prints the path of a picture. Use `name=@path` to
pass a file's raw UTF-8 text (for example `call agent_run_script script=@probe.applescript`), or
`@@text` for a literal leading `@`. `start` warns if `mcp-headless` or `mcp-stdio-bridge` is older
than `SheepStation/core/src`.
The [recipes](MCP-SERVER-DESIGN.md#opening-things-and-working-dialogs) cover Finder items and file
dialogs. The guest stops after 30 minutes unless you pass `--minutes`; `stop` deletes the copy and its
pictures. Each checkout can reach only the guest it started. Pass `--with-agent` to arm and launch
`SheepStation Agent` from the built Guest Tools disc so `agent_read`, `agent_get_script_dictionary`,
`agent_run_script`, and the other `agent_*` tools work.

The guest gets its own NVRAM, so settings such as the time zone last until `stop`. Three options of
`start` connect it to your Mac:

- `--share FOLDER` shows the folder in the guest as the disk `Unix`. The guest can change and delete
  files in it, and the Finder adds its own folders, so share a copy and not your work. Writable
  Shared Folders block `agent_run_script`.
- `--share-ro FOLDER` mounts the folder read-only as an extra Shared Folder root, which keeps
  `agent_run_script` available.
- `--forward PORT` passes `127.0.0.1:PORT` on your Mac to the same TCP port in the guest, which must
  get its address by DHCP, as a new system does. Ports below 1024 are not available.

### Trying things on a clean Mac

To test a release zip, or anything that changes macOS settings, use a throwaway macOS
copy: `tools/virtual-mac/throwaway-mac.sh -- 'command'`. [`VIRTUAL-MAC.md`](VIRTUAL-MAC.md) says when it
helps and when it does not: never for timing, graphics speed or Hypervisor.framework.

## Oracle boundaries

QEMU `mac99` with the same ROM is the primary behavioral oracle from NanoKernel entry onward. Its
OpenBIOS firmware is not Apple Open Firmware, device addresses can differ, and a QEMU run cannot
answer a SheepStation-only host integration question unless the corresponding producer exists there.

**A stalled oracle boot may be the swapped artifact, not the ROM family ([#974](https://github.com/khawkins98/NewSheep/issues/974)).** Some `.rom`-into-CD
pairings stop in OpenBIOS; `CD_IMAGE=<retail media> qemu-rig.sh` bypasses the swap. Classify a
caller-supplied medium's ROM with `rom_variant_classifier.py` before citing it. Archived investigation notes: [`archive/2026-11/planning/newsheep/2026-08-13-974-qemu-oracle.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-13-974-qemu-oracle.md)
and [`archive/2026-11/planning/newsheep/2026-08-13-974-v0213-904-boot3-frontier.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-13-974-v0213-904-boot3-frontier.md).

**One monitor sample is not a measurement.** A read taken while the NanoKernel runs with the MMU off
returns garbage for 68k low memory, and even MMU-on samples occasionally see a different mapping
(measured: 4/121 MMU-off, plus 4.3% of MMU-on samples divergent, on a live Finder). Require two
consecutive agreeing samples; a zero read is never a measured zero.

Compare the same boot stage. Early SheepShaver values must not be compared to a Finder-era QEMU
snapshot simply because both logs contain the same field. When the oracle does not implement a
host-triggered feature such as Console resize, use it only for the guest-side API contract and state
the missing producer.

## Verification and dispute rules

- Read full code context before banking a grep hit. Label a code-reading claim SUSPECTED until its
  surrounding control flow and data ownership are checked.
- A fix must change the claimed mechanism, not merely move the terminal sink.
- Test interlocked mechanisms together when each member is another's prerequisite; a one-variable
  bisect cannot refute a conjunction.
- Use two methods before naming a terminal cause. Prefer static contract/disassembly plus a live
  consumer observation or bounded intervention.
- When evidence disagrees, preserve both results and resolve the configuration, observation realm,
  and time boundary before choosing one.
- Never forge guest state to satisfy a consumer ([HOW-WE-WORK](HOW-WE-WORK.md)); temporary pokes stay
  gated, loud, classified and off the shipped path. Reopen rules: [ledger](FALSIFICATION-LEDGER.md).

## Product and guest-UI acceptance

- Packaged SheepStation journeys are indexed in
  [`../SheepShaver/e2e/README.md`](../../SheepShaver/e2e/README.md). Use the focused stage that owns the
  feature instead of composing an undocumented manual pass.
- Guest UI automation uses [`../SheepShaver/e2e/AGENT-API.md`](../../SheepShaver/e2e/AGENT-API.md).
  Discover menu coordinates from a held-menu capture; do not guess them.
- VNC supplies an absolute target, but NewWorld may converge through authentic relative ADB input.
  Use `click_when_converged()` or the documented three-second bound for location-sensitive actions.
- Browser/callback delivery is not guest delivery. Require the emulator-side input consumer and a
  visible or structured guest result.
- Authentic shutdown requires the guest command consumer, Cuda POWERDOWN, completed dumps, and the
  supervised final state. Force Stop is a separate destructive lifecycle and cannot substitute.

## Gate tiers

Choose `tools/gates.sh` tiers from [CONTRIBUTING's table](../../CONTRIBUTING.md#build-and-gate-selection); the queue rules are its [host gate lock](../../CONTRIBUTING.md#host-gate-lock).
A gate that did not run is **UNMEASURED**; record why, and never substitute a historical pass.

## Evidence routing

Mandatory onboarding stays short by routing campaign detail to its owner:

| Area | Canonical evidence |
|---|---|
| Current work | Open issues by priority label, and recent `git log origin/main` ([Starting a session](../../AGENTS.md#1-starting-a-session)) |
| ATI/Rage128/R100 bring-up (historical) | [`archive/2026-11/planning/newsheep/2026-08-03-681-ati-game-frontier.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-03-681-ati-game-frontier.md) (archived) |
| Exact-ROM families and compatibility | [`newworld-boot/SUPPORTED-ROMS.md`](../newworld-boot/SUPPORTED-ROMS.md), [`newworld-boot/ADDRESS-CODEX.md`](../newworld-boot/ADDRESS-CODEX.md), and the owning issue |
| Cuda, ADB, USB, display, ATA, and diagnostic contracts | [`../SheepShaver/docs/DIAGNOSTICS.md`](../../SheepShaver/docs/DIAGNOSTICS.md) and ADDRESS-CODEX |
| Performance measurements | The owning issue or PR. [`planning/PERF-EVIDENCE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/PERF-EVIDENCE.md) is the historical ledger; it is not exported, so public readers reach it in the private archive |
| Product capabilities and user controls | [`../SheepShaver/docs/USER-HANDBOOK.md`](../../SheepShaver/docs/USER-HANDBOOK.md) and [`../SheepStation/README.md`](../../SheepStation/README.md) |
| Refuted hypotheses | [`FALSIFICATION-LEDGER.md`](FALSIFICATION-LEDGER.md) and the private archive's [`docs/archive/`](https://github.com/khawkins98/NewSheep/tree/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive) |
| Raw captures cited in issues (`/Users/Shared/macemu/dumps/...`) | Maintainer-local evidence, not available to outside contributors ([maintainer host](../../CONTRIBUTING.md#maintainer-host)). The issue comments carry the summaries and numbers. |

Do not append session rounds here: promote durable invariants to their reference, put status in
the active issue, and edit only this routing table when a canonical home changes.
