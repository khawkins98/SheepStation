# SheepShaver `tools/` — the diagnostic & differential toolchain (single source of truth)

The index of every tool in this directory, grouped by what it's *for*. If you're staring at a boot
wall or a JIT bug, **start here** before writing a new probe or a new script — most of what you need
already exists (this index was created 2026-07-16 after an oracle-diff harness was nearly rebuilt from
scratch because it wasn't discoverable).

> These are Operation NewSheep diagnostic tools, not stock SheepShaver. All guest/env knobs are
> `NS_`-prefixed. Most are read-only observers.
>
> **Looking for an env-var rather than a script?** [`../docs/DIAGNOSTIC-INDEX.md`](../docs/DIAGNOSTIC-INDEX.md)
> is this page's companion: the complete `NS_*` catalogue — enforced complete by
> `<repo-root>/tools/env_inventory.py` — plus a question-keyed router. **This page indexes the *scripts*; that
> one indexes the *knobs*.** [`../docs/DIAGNOSTICS.md`](../docs/DIAGNOSTICS.md) holds the curated
> instrument matrix with its load-bearing blindspot column.

> **⛔ Standing hazard for every SHELL script in this directory: do not edit one while a run is
> executing it.** Bash parses a script incrementally from a byte offset in the file, so an in-place
> edit makes the running process resume inside the new bytes — the run then fails somewhere
> unrelated to the edit, with an error that names neither. Measured: `ss-slot-boot.sh` edited
> mid-boot failed during teardown; `qemu-rig.sh` edited mid-suite produced a bogus
> `KeyError: 'cap_held'` in a *different* tool. Check first (`ss-reap.sh --list`, or
> `pgrep -f <script>`), or edit a copy. Full mechanism and the direct demonstration:
> [`README-slots.md` § "Do not edit ANY shell script while a run is executing it"](README-slots.md#do-not-edit-any-shell-script-while-a-run-is-executing-it).

## ▶ START HERE — pick by symptom

| Your situation | Do this FIRST | Why / where |
|---|---|---|
| **Nothing works yet / fresh clone / new machine** | **`sheep doctor`** — configure state, build freshness, linked dylibs, every asset, prefs; each failure names its remedy. Then `sheep setup`. | `sheep` is the front door ([#355](https://github.com/khawkins98/NewSheep/issues/355)). Exits 0 only when a boot can actually succeed. |
| **"Just boot it"** (the supported Mac OS 9.2.2 path) | **`sheep boot [--gui]`** with no profile boots the universal 9.2.2 installer (`iso-922`, read-only) with its own v02.28 ROM. Use **`--optical ISO`**, **`--system DISK`** or **`--media IMAGE`** for your own 9.2.2 media; the exact ROM is read from that medium. | [Ordinary media boots](#setup--launch--the-sheep-front-door-355) below; SheepStation for the guided install |
| **Advanced: the 9.2.1 HEAVY diagnostic Finder rig** | `sheep boot --profile heavy-finder [--gui]` (v02.27 9.0.1 ROM + the pinned 9.2.1 ATA disk). A diagnostic/development baseline, not the supported product pairing. | `../../docs/newworld-boot/HEAVY-BOOT-GUIDE.md` — the runbook |
| **"Which profile do I boot?"** | `sheep profiles` — every profile grouped by support tier (supported 9.2.2 first, then product launcher bases, then advanced/legacy and research), with inheritance, gate count, declared assets, assertions. Never trust a profile name quoted in prose. | `boot-profiles/README.md`. Diagnostics: `heavy-baseline` = the CONTROL; `heavy-finder` = the 9.2.1 rig that boots to Finder. |
| **A boot wall** (park, SysError, hang, crash) | **`ss-trajdiff.py` — diff our 68k trajectory vs the QEMU oracle; it NAMES the first divergence.** Do NOT infer the wall from the sink PC / `d0` / HOT-PC. | The anti-re-rooting gate. `README-trajdiff.md` + `../docs/DIAGNOSTICS.md §"Trajectory diff vs the oracle"`. Ladder: `landmarks/`. |
| **"What does a WORKING boot do at this stage?"** | `qemu-boot-ladder.py` — samples a live `qemu-rig.sh` monitor for the landmark ORDER a working boot crosses (mount → `[0x64]` ROM→RAM → `$6e4` → Finder). Boot retail media with `CD_IMAGE=` when the ROM-swap path stalls. | Sequence oracle only. `docs/archive/2026-11/planning/newsheep/2026-08-13-974-qemu-oracle.md` |
| **"Is the guest actually PARKED, or waiting for a click?"** | **`ss-visual-capture.py`** — boots through the slot protocol with VNC on and captures a timed frame series, hashing each frame. Answers "what is on screen" and "is the picture still changing" in one boot. Observation only: it never clicks, types or moves. | `../../docs/archive/2026-11/newworld-boot/I1151-PARK-VISUAL-EVIDENCE.md` — the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park had NEVER been looked at; the answer was a frozen startup splash, nothing waiting. Needs a prefs template with `vncserver true` (`prefs-templates/visual-park-v0227.prefs`). |
| **"How fast is the guest actually running?" / "did my rate stimulus land?"** | **Read `[ARENA-WORK]`, NOT `[RATE-HEALTH] overall_blocks_per_s`** — every boot prints both at exit, no env var. ⛔ On a post-VM-shadow-publish arm the `[RATE-HEALTH]` field is in view for **~3 %** of the run and reads within **1.6 %** across arms that differ **22 %** in real speed; `[ARENA-WORK]` counts `do_instruction_jit` + `do_interpret`, covers **~98 %**, and separated the same six-point gate ladder **36x**. **Check each lane's `coverage N of M windows` line BEFORE quoting any rate**, and always NAME THE LANE — the lanes do not share a unit (blocks/sessions vs instructions) and the receipt refuses to pick one for you (`NO SINGLE DOSE`). `NS_ARENA_WORK_WINDOW_LOG=1` adds the per-window series. | `../docs/DIAGNOSTICS.md §"[ARENA-WORK]"`; findings in `../../docs/archive/2026-11/newworld-boot/I1166-ARENA-WORK-COUNTER.md` |
| **"Was the host busy during this run?" / "was this run really solo?"** | **Read the run's own `[TICK-HEALTH]` and `[RATE-HEALTH]` lines** — every boot prints both at exit, no env var. `resyncs=` is the dropped-tick counter; `cpu_per_wall` is the contention signal. Never re-derive host load from `ps` or a run LABEL — labels have been wrong. | `../docs/DIAGNOSTICS.md §"[TICK-HEALTH] / [RATE-HEALTH]"`; findings in `../../docs/archive/2026-11/newworld-boot/I1151-TIMING-HEALTH.md`. To make the tick late ON PURPOSE (deterministic, `n=1`, no second emulator): `NS_TICK_LATE_INJECT_US`. |
| **An instrument printed NOTHING on a diagnostic boot** | Read the run's **`[DUMP-REGISTRY] census`** line (stderr, every exit, no env var). `intercepted=0` means nothing was registered; **no census line at all** means the registry never ran — they are different facts and neither is a measured zero. | `../docs/DIAGNOSTICS.md §"[DUMP-REGISTRY]"`. Until 2026-09-04 `[DUMP-DONE]`'s `_exit()` silently discarded every atexit handler registered before it, so a static-init instrument's receipt was **guaranteed** absent on every `NS_TERM_DUMP` boot. |
| **A JIT codegen bug** (interp≠JIT) | `make test-jit` (the gate), then `jit-diff-sweep.py` (differential op-sweep vs the real interpreter) | `../../docs/TESTING.md` |
| **Need to boot for a diagnostic** | `sheep boot --profile <name>` (preflighted), or `ss-slot-boot.sh` directly. NEVER `pkill` — both are slot-leased with isolated prefs. | [`README-slots.md`](README-slots.md) owns the protocol |
| **"What does this profile actually set?"** | `ss-slot-boot.sh --print-resolved --profile <name>` — the fully resolved config after `INHERIT=`, without booting | one parser owns the format; `sheep` and CI both read this view |
| **"What would this launch RECORD say?"** (provenance, not config) | `ss-slot-boot.sh --dry-run[=DIR] --profile <name>` — writes the per-run `launch` file, its prefs and its `boot_sig`, then exits. No slot lease, no emulator; every config refusal still fires | [#1362](https://github.com/khawkins98/NewSheep/issues/1362). Checking a record used to need a real slot lease with `--binary /bin/echo`. First line is `dry_run=1`, so it is never mistaken for a boot receipt |
| **"Is this address 68k or PPC?"** (which probe?) | `classify-probe-target.py <addr>` — disassembles the bytes and emits one of four verdicts: `68k` or `PPC-native` (which probe is BLIND), `AMBIGUOUS` (bytes score as both — read the surrounding routine/caller to decide), or `OUT-OF-ROM` (address isn't in the ROM dump — it's arena/RAM, use paged-read + the r24 stream instead) | prevents the recurring blind-probe trap; the last two are non-answers, not failures — follow their printed fallback |
| **"Did X actually run?"** (absence claim) | trajectory tools + `NS_JIT_NO_CHAIN` certified true-negatives, NOT `NS_PROBE_PC` alone | `../docs/DIAGNOSTICS.md §probe blindness` |
| **A boot parks at a Disk First Aid alert** | it should not any more — see `NS_AUTO_CONFIRM_REPAIR` / `NS_REPAIR_DEBUG` | `../docs/DIAGNOSTICS.md`. A `[repair] WARNING` in an e2e log means the in-emulator gate failed and the host-side fallback (`sse2e/repair.py`) fired. |

## ★ Differential debugging (the oracle-vs-HEAVY toolchain — USE FIRST for boot walls)

The QEMU oracle boots this ROM to Finder; diffing against it *observes* the wall instead of guessing it.

> ⛔ **Instrument-vs-world trap (learned 2026-07-16 the hard way — cost a false "divergent path" conclusion):**
> 68k code runs under the ROM's PPC 68LC040 emulator, so **the PPC never executes AT a 68k PC.** The QEMU
> `pcs=` exec plugin (`qemu-memwatch-traj`) watches PPC EXECUTION → it is **BLIND to 68k landmarks** and reports
> a false `ORACLE_NEG` (0 hits) for them. For a 68k oracle landmark use the **r24 execution ring**
> (`qemu-r24-plugin.so`, VA-independent; `NS_R24_STOP_PC=0xffcXXXXX` proves reach). Only PPC-NATIVE ROM PCs
> may use `pcs=`. **`classify-probe-target.py` EVERY landmark first** — the same 68k-vs-PPC blindness that bites
> HEAVY probes bites the oracle capture.

| Tool | What it does |
|---|---|
| **`ss-trajdiff.py`** (+ `landmarks/*.yaml`, `README-trajdiff.md`) | **Control-flow FIRST-DIVERGENCE harness** — the earliest landmark where the oracle RAN but HEAVY did not = the root. Truth-protocol guards built in (unmeasured ≠ "did not run"). Live ladder: `landmarks/current-frontier.yaml`. |
| **`ss-systraj-diff.py`** (+ emulator gate `NS_M18_SYSTRAJ=LO:HI[:CAP]`) | **Loaded-System first-visit 68k trajectory differ ([#974](https://github.com/khawkins98/NewSheep/issues/974)).** Records the order in which distinct `r24` PCs in a guest range are first reached, then reports the first index at which two runs part, with a second run per arm as the within-arm noise floor. ⚠ **Cross-ROM-family use is `STRUCTURALLY UNABLE`, and the tool says so** (exit 3) instead of inventing an index: v02.27 and v02.13 arms booting the *same* System off the *same* disk share **0.0 %** of their loaded-System PCs — the ROM family, not the System file, decides where the System lands (VERIFIED, 6 runs; [`…-974-rung5-boundary.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/planning/newsheep/2026-08-13-974-rung5-boundary.md)). Sound **within** a family. Refuses UNMEASURED or differently-ranged inputs; flags CAP-REACHED (truncated) sequences; ordering reproduces only to ~55 entries. Caveat: values are raw `r24` **fetch** addresses (leader+2 and operand words) — translate via `ss-r24-leaders.py` before naming an instruction. |
| `ss-app-terminal-classify.py` | Fail-closed 68k application terminal classifier ([#1008](https://github.com/khawkins98/NewSheep/issues/1008)). Consumes `NS_M18_EXIT_TO_SHELL_TRACE` logs and an exact two-word `CurApName` identity; reports joined Display Manager request/results and distinguishes a terminal synchronous exception from `_ExitToShell`. A latest nonzero Display Manager result followed by exit is reported only as temporal precedence, not a causal response. Normal A/F-line dispatch is excluded. Missing liveness, duplicate keys, malformed required/numeric/identity fields, or duplicate, mismatched, out-of-order, or unmatched calls are `UNMEASURED`. |
| `ss-r24-leaders.py` | Canonicalize an `r24` fetch stream into 68k INSTRUCTION LEADERS (r24 = leader+2; raw r24 diffs are unsound). Use before any trajectory diff. |
| `r24-pathdiff.py` / `r24-runs.py` | Checked raw-capture comparisons and membership queries; capture closure and `+2` do not prove execution. See [capture scope](README-pathdiff.md#capture-completeness-and-scope). |
| **`ss-loadsys-diff.py`** | **Loaded-System-AWARE oracle differential ([#311](https://github.com/khawkins98/NewSheep/issues/311))** — for a park in loaded-System RAM (9.0.1) where the oracle boots 9.2.1, the loaded-System PCs don't transfer. Abstracts them away and compares which shared-9.0.1-ROM Toolbox routines each System invokes: OURS=park ROM leaders (weighted) vs ORACLE=every ROM PC on the oracle's full **non-wrapping** `NS_R24_STREAM` boot (cap-immune); DIFF=park routines the oracle NEVER runs = the HEAVY-only divergence. Found the ADB Manager (`0x5002bxxx`) as the milestone-5 park's top HEAVY-only routine. Needs `qemu-rig.sh --quit` + `NS_R24_STREAM`. |
| `ss-oracle-traj.py` | Offline query over a record-once oracle trajectory. |
| `ss-oracle-reach.py` | One-shot, **SOUND** "does the oracle ever execute guest PC X?" — use instead of inferring reachability from a capture that may simply not have covered it. |
| `ss-r4-forward-diff.py` | FORWARD trajectory diff from a **common anchor**: given a 68k PC both rigs reach, where do they first part company going forward? |
| `ss-bootstate-diff.py` / `ss-hnfo-diff.py` / `ss-sp-divergence.py` (`README-sp-divergence.md`) | [#201](https://github.com/khawkins98/NewSheep/issues/201)-class boot-state comparator; Hnfo record diff; stack-pointer divergence. |
| `ss-tracedb.py` / `ss-tracedb-capture-qemu.py` | Trace-DB `.jsonl` schema library and QEMU `[MEMWATCH]` fold. Kept only because `ss-trajdiff.py --oracle-tracedb` imports the library and `test_qemu_memwatch_pa.py` exercises the fold; the rest of the trace-DB / region-diff lane was retired in [#3646](https://github.com/khawkins98/NewSheep/issues/3646). |
| `reg-traj.py` (`README-regtraj.md`) | Register-trajectory diff. |
| `ss-converge.py` | Closed-loop hypothesis driver (intervention-over-inference; ddmin-style). |

## Oracle (QEMU) rig

| Tool | What it does |
|---|---|
| `qemu-rig.sh` | Boots QEMU mac99 as a behavioral oracle; leaves a monitor socket. The default remains the canonical 9.0.1-ROM/9.2.1 CD. `--ram-mib 256|512` selects QEMU guest RAM for ordinary and derived runs; the default stays 512 MiB except the pinned 9.2.2 installer arm, which remains fixed at 256 MiB. The selected value is in `run-policy.txt` and, for derived runs, `derive-record.txt`; `qemu-executable.json` retains the exact `-m` argv. Explicit selection refuses a conflicting `QEMU_EXTRA_ARGS -m` before the derived clone is made. `QEMU_DISK_IMAGE=/path/to/apm.dsk` instead attaches a caller-verified APM disk with `snapshot=on` and boots `-boot c`; the log stamps `ROM=from-disk` because the rig does not identify or rewrite that ROM. **`CD_IMAGE=/path/to/retail.toast` boots retail media as-is** (no ROM swap, medium's own System Folder ROM) and likewise stamps `ROM=from-cd … ss_delta=unverified` — identify that ROM with `rom_variant_classifier.py` before citing it. Use this when the swap path stalls in OpenBIOS: it is how **v02.13** (9.0.4) and **v02.21** (9.1) reach Finder ([#974](https://github.com/khawkins98/NewSheep/issues/974)). ⚠ behavioral only — MMIO addresses differ, never an address oracle. The rig is headless by default (`--no-vnc` is the explicit spelling), while monitor screendumps remain available. `--vnc` allocates a free loopback display; `--vnc-display N` or `--vnc-port PORT` selects one. VNC is always passed as `127.0.0.1:N`, and the endpoint is stamped in `qemu.log`. **`--ladder ''` bounds stage TIMING only and does NOT give you a probe-free capture** ([#1231](https://github.com/khawkins98/NewSheep/issues/1231)): TIMEOUT is always appended as a final stage, so an empty ladder still runs the full terminal probe set — `info qtree` + `info mtree` → `device-tree.txt`, nine `x /Nwx` guest reads plus a 32-instruction disasm → `probes.txt`, and a `screendump` → `finder.ppm`. It does buy the mitigating ordering that those all fire strictly AFTER the observation window closes (the single stage IS the timeout, so the loop sleeps first). **`--no-probes`** (alias `--no-final-probes`) is what actually suppresses them. A live QEMU child retains every stage deadline; with `--quit`, an exited exact child finalizes early because no capture remains. Process exit by itself does not establish guest-initiated shutdown; an independent QMP SHUTDOWN event is needed for that claim. The suppression is recorded positively in `run-policy.txt` (`final_probes=suppressed`) plus a line in `probes.txt`, so a receipt can assert it rather than infer it from a missing file. **`--log-cap BYTES`** is the only output bound the rig offers, and its **enforcer is named**: QEMU's stdout/stderr go to a FIFO whose sole consumer is `head -c BUDGET`, which stops writing and exits at the cap — after that QEMU either dies on SIGPIPE or its writes fail EPIPE, and `qemu.log` stopped either way (a run that hits the cap will usually lose QEMU; choose a cap you are willing to end the run on). The cap covers the whole file including the rig's pre-launch provenance preamble, and a cap smaller than that preamble is refused before launch. **Scope, honestly:** it bounds `$RUNDIR/qemu.log` ONLY — a `-D FILE` or plugin output path threaded through `QEMU_EXTRA_ARGS` is written by QEMU elsewhere and the rig cannot bound it, and with `--quit` a cap can truncate the plugin's atexit dump. `ulimit -f` is **disqualified** and must not be re-proposed: it is a real hard cap but applies to every file the QEMU process writes, including the multi-GiB derived disk clone. **`--screendump-at S[,S,...]`** is the only way to get a screen TIME SERIES: by default this rig takes **exactly one screendump, at `--timeout`** (`finder.ppm`) — the ladder produces `probes.txt` blocks at every stage and no frame at any of them, which is the single most important fact about it for any ordering question against a screen landmark ([#1349](https://github.com/khawkins98/NewSheep/issues/1349)). The listed seconds are merged into the ladder's own walk — one clock, one wakeup, and (since [#1349](https://github.com/khawkins98/NewSheep/issues/1349)) every ladder second is a **deadline against t0** rather than a sum of sleeps, so a slow stage no longer pushes later frames back — written as `screen-t<NNN>.ppm/.png`, and indexed in `screendumps.txt` with the requested second, the actual seconds after t0, the epoch, and whether a file was really written; `--no-probes` suppresses the series too. **The clock anchor is `t0` = the QEMU LAUNCH instant, not script invocation** — the rig does unbounded pre-launch work (media resolution, and on `QEMU_DISK_DERIVE` a multi-GB clone + SHA-256), so a side-poller anchored on "when I started the rig" is wrong by that whole interval. `t0` is printed beside the `QEMU PID:` line (`QEMU t0: epoch=… setup before launch took Ns`) and recorded in `run-policy.txt` as `t0_epoch`/`t0_iso`/`rig_invoked_epoch`/`prelaunch_setup_secs`. Offline contracts: `test_qemu_rig_probe_policy.py`. **`--quit`** sends monitor `quit` at the end so a loaded TCG plugin flushes its atexit dump — REQUIRED to capture a plugin ring/stream (the dump lands in `$RUNDIR/qemu.log`, QEMU's own stderr, NOT the script stdout). It waits boundedly, treats an exited zombie child as ready to reap, then uses exact-launched-PID SIGTERM and finally SIGKILL only as bounded fallbacks; `qemu-finalization.txt` records the path, reaping state, and raw Bash `wait_status`. That raw value is not an unambiguous emulator exit classification: a signal and ordinary exit can share it (for example, 143); `UNAVAILABLE` means this shell obtained no owned wait result and names a retained `qemu-finalization-wait.stderr` diagnostic when one exists. Without `--quit` the rig preserves its historical behavior and leaves QEMU running (the "0 transitions" trap). |
| `chrp-transition-custody.py` | Offline [#1516](https://github.com/khawkins98/NewSheep/issues/1516)/[#1523](https://github.com/khawkins98/NewSheep/issues/1523) validator for one already-retained `ss-slot-boot.sh` run; it never launches SheepShaver. It joins the raw `SLOT=/RUNDIR=/EXIT=/TIMED_OUT=/LOG=` receipt, same-run `launch` and `boot.log`, source/binary/ROM/ELF/prefs byte observations, and the v02.27 `[S2B-LOADER]` ELF receipt. ON requires one ARMED primary packet with its `later` witness and one frozen relocated-entry audit: both must join at `00f10000`, and the audit lane must match the explicit resolved `NS_USE_JIT` value. The primary packet must precede `TERM-DUMP`; the atexit audit may follow it. Their outcomes remain separate: a retained DIVERGED audit can still have complete custody, while an audit with no first observation cannot authenticate the entry and is incomplete. OFF requires one OFF line and same-log later witness, with no entry audit. Missing, duplicate, malformed, unjoined, or escalated capture is `INCOMPLETE`. A controlled timeout is admissible only with `EXIT=0 TIMED_OUT=1`, its sole primary witness before `[TERM-DUMP]`, and one `[DUMP-DONE]` completion after it; raw `1/1`, `124/1`, and `137/1` are refused. Custody completion never calls the guest boot successful; hashes are file observations, not loaded-image proof. Synthetic tests: `python3 SheepShaver/tools/test_chrp_transition_custody.py -v` and `python3 SheepShaver/tools/test_chrp_transition_preexec.py -v`. |
| `qemu-supervise.py` (+ `test_qemu_supervise.py`) | **Exact-PID custody supervisor for one child** — wrap `qemu-rig.sh` (or anything else) and get the append-only `supervision.jsonl` the accepted [#1151](https://github.com/khawkins98/NewSheep/issues/1151) QEMU packets cite but that no tool in the tree emitted ([#1232](https://github.com/khawkins98/NewSheep/issues/1232)). Records the child PID, its `ps` start time, every signal sent, the measured stopping latency, a bounded-capture summary, and the child's **true** wait status — or the literal `UNAVAILABLE`; the supervisor's own exit code is never substituted for it (`wrapper0 is not QEMU0`). Stops boundedly: SIGTERM first so the child's own exit telemetry runs, SIGKILL after `--term-grace`. `--stop-after SEC` / `--stop-on-marker STR` interrupt the child **before** the rig's terminal probe phase (`run_probe_stage` + `capture_device_tree` + `screendump` all fire at the rig's TIMEOUT stage). `--max-bytes`/`--max-lines` are enforced by a reader that stops WRITING at the cap and keeps draining (so the child is never blocked into a different run) — they bound the CAPTURE, not the child's production, and the record reports `bytes_seen` vs `bytes_written` so the difference is visible. `--observe-pid-file` records a grandchild PID (e.g. the rig's `qemu.pid`) **read-only** — presence/absence via signal 0, plus a `ps` start-time comparison against PID reuse; it never signals it and never claims its wait status. ⛔ There is **no flag that takes a PID to signal**, and no `pkill`/`killall`/process-group path: `Custody.signal()` refuses any PID this supervisor did not start. ⚠ **This tool is NEW.** It did not produce the historical packets and does not make their probe-suppression or PID-custody properties reproducible; its record shape is derived from what those packets CLAIM. Testable with no QEMU at all: `python3 SheepShaver/tools/test_qemu_supervise.py` (20 fake-child tests, ~5s). |
| `ss-oracle-reach.py` | One-PC-at-a-time, truth-guarded 68k reachability probe: `REACHED`, sound `NOT-REACHED` only after Finder, or `UNMEASURED`. It translates only canonical ROM PCs (`0x50000000..0x503fffff` ↔ `0xffc00000..0xffffffff`). Every other address is passed raw with `NS_R24_NOFILTER=1`. ⚠ A raw loaded-System RAM PC such as oracle `0x004cf310` is valid for probing that run, but relocated System addresses are **not cross-rig portable identities**; obtain the PC from the oracle/config being tested. |
| `qemu-mon.py` / `qemu-rsp-ppc.py` (`README-rsp-ppc.md`) | ANSI-clean monitor client; PPC RSP breakpoint/register/memory reader (one capture per launch). |
| `qemu-mondump.py` | Dumps a range of guest **VIRTUAL** memory from a live rig run to a file, chunked so ranges bigger than one monitor response work, zero-filling unreadable words so byte N is always guest `START+N`. Feeds `mac-resource-provenance.py`. ⚠ Uses `x` (virtual): `xp` at low addresses returns the NanoKernel's pages, not 68k low memory. ⚠ A freed-and-reused block reads as whatever now occupies it — for transient code capture at the event with `qemu-memwatch-plugin.c`'s `mem=`. *(Salvaged from `research/974-producer` `2be369932`; see `../../docs/newworld-boot/SALVAGE-INDEX.md`.)* |
| `mac-resource-provenance.py` | **"Which file did this live guest code come from?"** A probe names a *writer* by 68k PC, but a guest address is not provenance. This matches the executing bytes against MacBinary extracts of the boot medium (System, Enabler, System Resources, Finder, ROM) and names the resource type/id they sit in. Verbs: `match` (32-byte window lookup → file offset, fork, type/id, load delta) and `sweep` (many windows; the right file is the one whose matches share ONE delta). Named `'gpch'` 16/669 and `'boot'` 3 for [#974](https://github.com/khawkins98/NewSheep/issues/974). Extract inputs with `hcopy -m` — a plain copy drops the resource fork. ⚠ `hmount` WRITES the image; never point it at original media. *(Salvaged from `research/974-producer` `2be369932`.)* |
| `qemu-*-plugin.c` (`qemu-r24`, `qemu-gestalt-observer`, `qemu-memwatch`, `qemu-memwatch-traj`, `qemu-mmtrack`, `qemu-lr-probe`, `qemu-r2-probe`, `qemu-h1`, `qemu-gsl-order`) | TCG plugins: r24 stream, memory-watch, PC-landmark (`pcs=`) capture, MMIO track, etc. `qemu-gestalt-observer` is default-inert and, when `NS_QEMU_GESTALT_OBSERVER=1`, records two read-only authentic `_Gestalt('flmp')`/`_Gestalt('vm  ')` entry/return pairs from the DR register file; it never calls a trap or writes guest state. Its separately gated ptch/420 mode also records the exact payload `+0x132c`/opcode `0x4a10` live A0 byte through QEMU's guest-virtual memory read API; a missing boundary, opcode mismatch, register failure, or guest read failure is explicitly INCONCLUSIVE, and raw A0 is not a portable identity. That same ptch gate follows one chain-owned selector-0 FE06/NanoKernel bridge through seven exact NanoKernel words—including `f187c0/48000008` and `f187c8/7d1042a6`—then authenticates `6806da60/2c03ffff` with R3 zero. The QEMU guest-vaddr API is current-execution-context sensitive: the 68k wrapper arms the receipt, while the exact `f18640` word is read and authenticated only by its native PPC execution callback; an unavailable early 68k-context read does not prove NK bytes are absent. It is a bridge retirement/result relation—not a BLR or ABI-preservation claim—and distinguishes sequence REJECT from observer UNAVAILABLE. `qemu-lr-probe` can dump bounded memory relative to a live register (`mem_reg`, `mem_off`, `mem_len`) for dynamic-record following. `qemu-gsl-order` records ordered GetSharedLibrary entry/result tuples and reports pending/overflow/read/register integrity controls for Sheep/QEMU CFM comparison. **`qemu-memwatch` takes `regs=rN`** — log a GPR on every match; **r24 is the 68k PC**, and without it a low-memory store PC is only arena dispatch fabric (`0x680662a8`) and names nothing. QEMU splits plugin args on commas, so repeat the key: `regs=r24,regs=r1`. This is how the `[0x64]` autovector producer was named ([#974](https://github.com/khawkins98/NewSheep/issues/974), `2026-08-13-974-64-install-producer.md`). **`mem=rN:OFF:LEN`** (and **`mem=@0xADDR:LEN`**, absolute) hex-dumps up to 4 bounded windows on every match: `mem=r1:-16:512` dumps the **68k stack** (on the QEMU 9.0.4/v02.13 ROM emulator the 68k a7 is **r1**, NOT r23 — measured; r22 is a6), which is how the installer's CALLER was named ([#974](https://github.com/khawkins98/NewSheep/issues/974), `2026-08-13-974-64-install-caller.md`); the absolute form is the only way to read TRANSIENT loaded code that is freed before the run ends. Positive control: `mem=r24:-8:16` must show the matched store's own instruction bytes; the QEMU **gdb stub is NOT a substitute** — `Z2` write watchpoints failed their own positive control and wedged the monitor. Build with the `cc -shared` command in each source header/relevant README. The `NS_QEMU_VM_SELECTOR_CENSUS=1` mode (default-inert; implies the ptch gate) censuses **every** selector issued on the `$FE06` VM-dispatch bridge, keyed on the NanoKernel `VMTab` numbers -- selectors are CONTENT, so this is the one cross-emulator comparison the [#974](https://github.com/khawkins98/NewSheep/issues/974) address gap does not poison. It edge-detects the DR's 68k PC (r24 is pinned across the whole trap), authenticates each stub by `moveq #N,d0` + live `d0 == N` inside the table anchored on stub 0's byte signature, and does NOT require an `rts` after the trap (selectors 0x0a/0x0b store their result first). It can UNDERCOUNT: a selector that appears was issued; one that does not is not proven absent. **⚠ WINDOW ([#1300](https://github.com/khawkins98/NewSheep/issues/1300), fixed 2026-09-11): the census used to stop being called at `PTCH_DONE`** — set at the organic `Gestalt('vm  ')` result, i.e. VM bring-up, a few seconds into a 180 s boot — so every count read as a run-wide figure while covering only bring-up, and it reported `VMMarkResident` as never issued when the guest issues it ~10,000 times after Finder. When the census is armed it now polls to the end and states its own window: per-selector `calls_after_ptch_done=` plus a run-wide `post_ptch_done_pc_edges=` / `post_done_window=MEASURED|VOID-UNMEASURED` in-band witness counted by the same call site. A `VOID-UNMEASURED` run's post-bring-up zeros are UNMEASURED, not counts of 0. Keeping it armed to the end slows the guest, so counts are lower bounds. Findings: `docs/archive/2026-11/newworld-boot/I1151-QEMU-SELECTOR-CENSUS.md`, `docs/archive/2026-11/newworld-boot/I1300-ORACLE-SELECTOR-DIFFERENTIAL.md`. The **`NS_QEMU_STARTVM_DWELL=1`** mode (default-inert; implies the ptch gate) answers [#1166](https://github.com/khawkins98/NewSheep/issues/1166)'s dwell question on the oracle: it times payload `+0x7836` (StartVM's IPL-7 unmask) to the worker's **exit band** `+0x78aa..+0x78f8` and reports 68k fetches, arena dispatches, `Ticks` delta, the `[$0160]`/`VMGlobals+72/+74` defer cells at both ends, the `+0x4f96`/`+0x3aea`/`+0x3b4a` acquire-release counts, and the in-window VBR forwarding-stub histogram. **Match a BAND, never one instruction** -- `+0x78f8` is fetched **0 times run-wide** at arena-block granularity, and matching it alone produced a false "the rts never executes"; the mode therefore carries a run-wide **endpoint observability control** (per-band-member fetch counts) and a **payload-return timestamp** as a hard upper bound. `Ticks` is read twice at every endpoint (`TICKS-READ-INCONSISTENT` on disagreement) because hazard 5.3 makes a single low-memory read context-dependent; it is a valid EVENT COUNT and **not a clock** (71-94 per 13 ms window). Findings: `docs/archive/2026-11/newworld-boot/I1166-QEMU-DWELL-ORACLE.md`. The additional `NS_QEMU_FINAL_SELECTION_RECEIPT=1` mode waits for the active chain-owned selector-0 generation, discovers the disk-ROM scheduler by bounded content, and records final selection, TCB→CB, raw/architectural SRRs, real `rfi`, and exact resume relation for one owned transaction; it requires the qemu-rig snapshot provenance marker and reports failed reads as `UNAVAILABLE`, never zeros. |
| `qemu-heap-snapshot.py` | HEAVY↔QEMU heap differential snapshot. |

### [#1166](https://github.com/khawkins98/NewSheep/issues/1166) post-selector12 semantic trajectory

`NS_QEMU_PTCH420_SEMANTIC_TRAJECTORY=1` enables a default-off, read-only mode in
`qemu-gestalt-observer-plugin.c`. It authenticates ptch/420 by extent `0x7c20` and prefix
`d5e69250`, then arms only on the payload-relative selector-13 return token `+0x4c58`.
It emits the nine `SEM-LANDMARK` events in
`landmarks/1166-post-selector12-semantic.yaml`; vector stubs 22 and 26 normalize to
`interrupt-service` while `route=22|26` remains non-crowning raw detail. The first outside
event is accepted only after the selector-12 wrapper and handler return chain proves the saved
A7 relations (entry, `+4`, `+6`, then `+10`), so it is the actual control-transfer witness rather
than an interrupt or run-local address comparison. Any register/stack read failure makes the
receipt unmeasured (`read_fail=1`). The arm is emitted only after the organic VM result reports
error low-word zero with both VM-present and file-mapping attribute bits; ptch identity alone
does not establish `postpublish=1`.

The tail is capped at 1,000,000 de-duplicated r24 transitions. `closed=1` requires the ordered
`defer0 -> acquire -> defer1 -> release -> resume783a` chain. ATA command 856 is not visible to
this recorder and must be admitted separately from the run log. Build using the command in the
plugin source header, run through `qemu-rig.sh --quit` with a private derived disk, and fold the
result using `ss-trajdiff.py --fold-oracle-landmarks`.
| `qemu-boot-ladder.py` | **"What order does a WORKING boot cross its landmarks?"** — samples a live `qemu-rig.sh` monitor socket on an interval and prints a CSV plus a CHANGE log naming the first sample at which each landmark moved: Ticks `[0x16a]`, `BootDrive [0x210]`, `DefVCBPtr [0x352]` (mount), `[0x64]` level-1 autovector (ROM stub → RAM System handler), `$6e4` VBL chain, `CurApName [0x910]` (= "Finder"). Measured v02.13 order: mount → `[0x64]` ROM→RAM → `$6e4` ROM→RAM → Finder. `python3 qemu-boot-ladder.py --sock <rundir>/mon.sock --interval 1 --duration 120 --csv out.csv`. ⚠ **sequence oracle only — never compare its addresses to ours.** ⚠ **one sample is not a measurement:** samples taken with the MMU off return garbage for 68k low memory (the tool discards them) and ~4% of MMU-on samples still read a different mapping — require two consecutive agreeing samples. Ladder + evidence: `../../docs/archive/2026-11/planning/newsheep/2026-08-13-974-qemu-oracle.md`. |

## Run-to-run determinism diff — `ss-determinism-diff` ([#1938](https://github.com/khawkins98/NewSheep/issues/1938) Stage A)

**Question it answers:** two boots of one binary on one medium, with the same pinned inputs —
where do they first stop executing the same guest path, and on which host-timed input?

1. Pin the inputs: [`docs/TESTING.md` "Run-to-run determinism runs: the input pin set"](../../docs/TESTING.md#run-to-run-determinism-runs-the-input-pin-set-1938-stage-0).
2. Boot each arm through `ss-slot-boot.sh --exclusive` on a **different `--slot`**, with
   `--env NS_DETLOG=detlog.bin --env NS_DETLOG_BUDGET=<records> --env NS_RTC_EPOCH=<secs>`.
   The relative log path resolves against `$HOME`, which the wrapper sets to the run directory.
   The run ends itself at the budget (`[DETLOG] BUDGET reached ...`, then the existing clean
   CPU unwind), so a slow arm is never cut off by wall time. For scale, from one smoke run
   (9.0.1 ROM, VM off, `heavy-finder-v0227`, COW clone of the q314 ATA disk, 2026-09-23): the
   first 200,000 records took about 3 s of wall time. 199,951 of them were `DEC_READ` from one
   early-boot spin at `pc=0020fed4`, and all ran in the cached-interpreter lane. The other 49
   were `IRQ_POLL`. One run is not a rate. Size the budget for the window your
   pre-registration names.

   **Work budget ([#2003](https://github.com/khawkins98/NewSheep/issues/2003)).** That spin is why a record budget can end two arms at different
   guest points: in the [#1938](https://github.com/khawkins98/NewSheep/issues/1938) armed-tick matrix, arm U2 spent 799,902 of its 800,000 records in
   it and never left the Trampoline ([#1953](https://github.com/khawkins98/NewSheep/issues/1953)). `--env NS_DETLOG_BUDGET_WORK=<units>` (or
   `NS_DETLOG_BUDGET=work:<units>`) ends the window at the first CPU record whose [#1950](https://github.com/khawkins98/NewSheep/issues/1950) work
   counter is at or past `<units>`, however many records a spin wrote first. The counter counts
   only under `--env NS_VIRT_TICK=icount` or `--env NS_GUEST_CLOCK=work` ([#1994](https://github.com/khawkins98/NewSheep/issues/1994)); without
   either the run exits 2 with `[DETLOG] FATAL` before any guest code. The header records `end=BUDGET-WORK`, `budget_work` and `final_work`.
   Both budgets may be armed; the first one reached ends the window.
3. `ss-determinism-diff <rundir A> <rundir B>` prints both arms' counts, the lease env delta,
   and one `VERDICT` line.

**What it compares.** Timer values are host time. So are the register hashes once a timer
value lands in a GPR. Both therefore differ from the first read on every pair, and comparing
them would name record 0 every time. The **primary** comparison is instead the guest
**path**: the sequence of `(kind, pc)`. Before comparing, consecutive identical `(kind, pc)`
records (a spin loop, such as the DEC poll above) collapse into one element, because the
number of spin iterations is itself host time. On the smoke log above, 200,000 records
collapse to 35 path elements. The verdicts:

| Verdict | Exit | Meaning |
|---|---|---|
| `IDENTICAL-OVER-BUDGET` | 0 | Same path and same spin lengths over the budget. Values may still differ; see the annotations. |
| `SPIN-LENGTH-ONLY` | 3 | Same path, but at least one spin ran a different number of iterations. It prints `SPIN-LENGTH at pc=X KIND: a=n b=m` and keeps aligning after the spin. The last spin before the budget cut is excluded, because the arm that spun less has budget left over. |
| `PATH-DIVERGED(kind, pc, index)` | 1 | The first path element that differs, named by arm A's kind, pc and record index. It prints a **candidate cause**: the last host-time-valued CPU read (`MFTB`, `DEC_READ`, `VIA_TIME_READ`, `MICROSECONDS`, `TM_RMV`, `TM_INTERRUPT`) before that point whose value differed. When there is none, it compares **host-thread record counts** per kind (`HOST_INTFLAG` split by flag) up to each arm's own split record and prints `candidate cause (host, APPROXIMATE): KIND delivered a vs b before the split`; only if those agree too does it print `NONE`. When either arm has `VTICK` records (`NS_VIRT_TICK=icount`, [#1950](https://github.com/khawkins98/NewSheep/issues/1950)), the tick's `HOST_INTFLAG(flag=0x1 VIA)` and `HOST_VEC_3F00` records are written by the CPU thread, so they are left out of both arms' counts and a `note:` line says so. The tick itself is then the `VTICK` path element. It also prints K preceding path elements per arm and nearby host-thread records. |
| `FATAL-HARNESS: ...` | 2 | The inputs cannot be compared. This is not a guest result. That includes a pair whose armed budget kinds (`records`, `work`, `records+work`) or budget values differ ([#2003](https://github.com/khawkins98/NewSheep/issues/2003)): windows cut by different rules are not one window measured twice. |

Each arm's line names the budget that ended it (`ended_by=records|work`), its armed
`budget_kinds`, and `final_work`. When both kinds are armed in both arms and the arms end by
different ones, an annotation says so and only the common path prefix is compared.

The first value, reghash and ordinal differences are printed as **annotations** only. Inside a
matched spin, values are compared position by position, plus last against last (the read that
ended the spin). An interrupt consumed at a different point shows as a path divergence: the
`IRQ_POLL` record's pc, or its kind against the other arm's record, differs. That is intended,
because it is one of the host-time effects this tool exists to locate.

What is recorded, and the ordinal the records are keyed by (four existing per-lane dispatch
counters, not retired instructions), are documented in
[`../src/include/ns_detlog.h`](../src/include/ns_detlog.h). Run identity is bound to each
slot's lease through `exact_lease_identity()` and the log's writer PID. The lease is per slot
and the slot's next run overwrites it. That is why the two arms need different slots.

⚠ **Perturbation, and what is still owed before any claim.** Arming the log adds work on the
CPU thread: a four-counter read, a GPR hash and a 64-byte store per mftb, DEC read, VIA
timer/IFR read, Microseconds call, Time Manager call and consuming interrupt poll. That can change the guest timing it measures ([#1351](https://github.com/khawkins98/NewSheep/issues/1351)). Before any
result from this tool is used as evidence, a pre-registered **log-on vs log-off** comparison
on proxy bands both arms print (for example `[ARENA-WORK]` lane totals over a fixed window)
must show that arming the log does not move them. This tool and the PR that added it make
**no** such claim. Further limits:
- The candidate cause is a correlation, not a proof. It is the latest differing timer read
  before the split. An input the log does not collect can still split the path unseen; the
  list of what is and is not recorded is in `ns_detlog.h`.
- The host candidate cause is weaker again. Host records carry an **approximate** ordinal (a
  relaxed read of the CPU counters from another thread), so a delivery racing the split can
  count on either side, and a count difference says the host thread ran ahead in one arm, not
  that the extra delivery was consumed before the guest branched. On the [#1938](https://github.com/khawkins98/NewSheep/issues/1938) C1/C2 pair
  (2026-09-23, loaded host) it reads `HOST_TICKS_16A delivered 24 vs 19` and the same for
  `HOST_INTFLAG(flag=0x1 VIA)`. If an arm's keep-first host ring overflowed before its
  split, the tool prints `candidate cause: UNMEASURED` instead, because the counts are
  truncated. The ring holds 1,048,576 records since [#1953](https://github.com/khawkins98/NewSheep/issues/1953), since a 1 kHz scheduler timer
  filled the old 65,536 halfway through a 300 s smoke run.
- The budget counts every CPU-ring record, including the [#1953](https://github.com/khawkins98/NewSheep/issues/1953) kinds, so the same budget
  covers less guest progress on a binary that has them. Compare arms from one binary only
  (the tool refuses two executables).
- Two different code paths that happen to produce the same `(kind, pc)` sequence of logged
  events are reported as identical.

Tests: `test_ss_determinism_diff.py` covers value-only differences (which must not be a path
divergence), spin length, and a positive control in which a timer read at record 37 differs,
the branch at record 40 differs, and the tool must name both. The ring writer's tests are in
`../src/machine/test_ns_detlog.cpp`.

## Host-load A/B harness — `ns-load-ab` ([#1938](https://github.com/khawkins98/NewSheep/issues/1938) acceptance, [#1608](https://github.com/khawkins98/NewSheep/issues/1608) stimulus)

**Question it answers:** does a controlled host stressor, applied only during one arm, change the
guest outcome of a named recipe? It is the acceptance instrument for [#1938](https://github.com/khawkins98/NewSheep/issues/1938) ("host load must stop
changing guest outcomes").

**Binary pinning ([#2081](https://github.com/khawkins98/NewSheep/issues/2081)).** At pre-registration the binary is copied once into a read-only,
content-addressed store (`$NS_BIN_STORE`, default `/Users/Shared/macemu/bin-store/<sha256>/`), and every
arm launches that copy via `sheep boot -- --binary`. Rebuilding or deleting the checkout mid-matrix
cannot change what later arms run. `plan.txt` and `matrix.json` record `binary_source` and the stored
`binary`. `--no-bin-store` restores in-place launching, for fixtures. Only an `interleaved` or `abba`
matrix may print a timing-band verdict. `--order blocked` still compares outcomes, but reports every
timing cell as `UNMEASURED` ([#2081](https://github.com/khawkins98/NewSheep/issues/2081)).

```sh
SheepShaver/tools/ns-load-ab --recipe vmoff-finder -n 2 \
  --condition 'Q=quiet,timeout=300' \
  --condition 'S=sigstop:50/50,after=start,timeout=360' \
  --condition 'L=cpu:12,lead=60,timeout=360' \
  [--cond-env S NS_VIRT_TICK=icount] [--dry-run]
```

Pass `--recipe newworld-e2e-v0228` to select the Mac OS 9.2.2 installer recipe.

```sh
SheepShaver/tools/ns-load-ab --recipe newworld-e2e-v0228 \
  --condition Q=quiet --condition L=cpu:2 --dry-run
```

The recipe uses the exact v02.28 ROM with Coherent Memory and pins the hybrid
VM-off policy (`NS_M18_GUEST_VM_OFF=1`). The dry run requires no media. Remove
`--dry-run` to verify a private copy of `iso-922` and launch. Each arm uses that
copy for its CD attachment and private ATA wrapper. To qualify, an arm needs
matching launch and ATA backend receipts, the final architecture and VM policy,
and a Mac OS 9.2.2 `[SYSV]` receipt.
Live qualification is unmeasured.

For a VM comparison on an authored ATA recipe or profile, add
`--vm-arm guest-on|guest-off|forced-stub --vm-image IMAGE` to each matrix.
`--vm-image` must be the profile's ATA source image. The check runs
before `--dry-run` returns or any boot starts. `guest-on` requires an authored ON
`'vm  '` preference and `NS_M18_GUEST_VM_OFF=0`. `guest-off` requires an authored OFF
preference and the same unforced route. `forced-stub` requires an authored ON
preference and `NS_M18_GUEST_VM_OFF=1` with `NS_M18_VM_OFF_VMOFFERR=0` (the [#1198](https://github.com/khawkins98/NewSheep/issues/1198)
StartVM stub). Each condition's effective env is checked after profile inheritance
and `--env`/`--cond-env` overrides. Missing or unreadable preference, a mismatched
source image, or an ambiguous route returns `FATAL-HARNESS` before launch. The
admission receipt is retained in `matrix.json` and `plan.txt`; it proves the
preflight configuration, not guest startup success. In particular, the existing
`vmon-finder` medium currently has **no authored record** and cannot pass this
strict admission until a guest-authored ON record is captured. A default-on
inference is unsuitable for a matched VM timing pair.

Use a separate profile that names each authored medium, then pass its exact image.
For example, a VM-off profile with `ATA_IMAGE=disk-my-guest-off` and an OFF record:

```sh
SheepShaver/tools/ns-load-ab --profile my-guest-off --vm-arm guest-off \
  --vm-image "$(SheepShaver/tools/sheep resolve disk-my-guest-off)" \
  --env NS_M18_GUEST_VM_OFF=0 --condition Q=quiet --condition L=cpu:2 --dry-run
```

The example requires a local `disk-my-guest-off` asset/profile and is **UNRUN**.
Keep the ROM, System and boot-medium content matched between the authored ON and
OFF images; the admission check verifies the named source and preference only.

- **Conditions.** `quiet`; `cpu:<n>|cpu:perf` (pure-spin workers reaped by their own PIDs,
  `lead=<s>` starts them before launch); `sigstop:<stop_ms>/<run_ms>` on the lease's `emu_pid`
  only, with `after=start|delay:<s>|marker:<text>|marker:sel7` and `window=<s>`. ⚠ **Stop comes
  first**: [#1608](https://github.com/khawkins98/NewSheep/issues/1608)'s "20/80" (run 20, stop 80) is `sigstop:80/20` here; the plan prints the stopped
  fraction. `bite=<scope.key><op><n>` voids an arm whose stimulus receipt (`gclk.*` from a
  `[GCLK] ... ratio=` line, `stim.*`, `load.during_max`) shows it did not bite.
- **Every arm** acquires exclusive `/tmp/ns-boot-flock` admission (`ns_flock.py`),
  passes `--exclusive` and its own `--slot` (in `0..15`), gets `sheep`'s fresh per-run media clone, the
  [TESTING.md pin set](../../docs/TESTING.md#run-to-run-determinism-runs-the-input-pin-set-1938-stage-0),
  `NS_EXIT_RAMDUMP` (for `$AF0`), and `ns-loadgate.sh sample/monitor/report` (recorded, never
  gating). Identity is the slot lease through `exact_lease_identity()`; env that did not reach the
  launch record, a missing `[RTC-EPOCH] ARMED`, shared media or an unapplied stimulus is
  `FATAL-HARNESS`, never a score. `--stop-after-ready S` (default 45 s) SIGTERMs the lease-verified
  `emu_pid` that long after `[READY]`.
- **Scored:** milestones, host faults, final `$AF0` (exit dump, offset = PA; `[UI-AUTH]` samples
  when armed), and exit reason. A clean timing matrix also scores ticks-at-`[READY]` (guest
  `0x16a` from the `[READY] ... ticks=` line) against the baseline band.
  Wall offsets, ticks per wall second, `[RATE-HEALTH]`, `[VIRT-TICK] REPORT` and `[GCLK]` are
  printed as diagnostics only.
- **Verdicts.** Per condition pair: `SAME-OUTCOME` / `DIFFERENT-OUTCOME` / `FATAL-HARNESS`
  (`CENSORED` under `--timeout-policy censored`), with n and every arm's raw key, and a
  `NOT-ATTRIBUTABLE` note when the baseline itself varies. In a protected matrix, per-cell
  timing `PASS` requires every arm to reach `[READY]` with no DSErrCode in `$AF0`
  (`0000` or `ffff`; a healthy VM-off arm ends
  at `0000`) and ticks inside the baseline band (median ± max(spread, 10%)). No rate is printed for n < 3. Output: `matrix.json`, `REPORT.txt`, and per-arm copies of
  `boot.log`, `lease`, `launch`, prefs, loadgate log, identity and command, under `--evidence`
  (default `<dumps root>/<label-prefix>/`; the root is `NS_DUMPS_DIR` or see
  [Developer dumps root](../../docs/planning/newsheep/ASSETS-AND-TOOLING.md#developer-dumps-root)).
- **Host hygiene.** Every arm serializes emulators via exclusive `/tmp/ns-boot-flock`
  admission; the separate build/gate measurement hold (`ns-measurement-lease.sh` /
  `gate-hold`) was retired in [#39](https://github.com/khawkins98/SheepStation/issues/39)
  ([README-slots](README-slots.md#measurement-leases-hold-builds-and-gates-1938-host-hygiene)).
  A pre-registered matrix with all cells `clean=0` runs as `outcome-only`: it cannot score
  timing bands or wall-clock progress, and overlapping builds are recorded as context rather
  than voiding the arm. Use an admitted guest point for an outcome whose wall-time censoring
  could otherwise change the result. Record overlapping builds as a possible cause of a changed
  outcome; an unbalanced overlap cannot isolate the named stressor as the cause. A gate run that
  overlaps intentional CPU stress cannot claim a quiet-host cost score merely because the outcome
  boot omitted its build lease.
  A **compiler census** (`clang`, `cc1`, `cc1plus`, `ld`, `ld64`, `ccache`, `make`, `gcc`, `g++`,
  and `-m unittest`/`pytest` runners outside the harness's own process tree) is sampled before
  launch, every `--census-interval` seconds (default `--load-interval`) and after the arm. In a
  clean cell (`clean=1`; the default for `quiet`, and `clean=0` for loaded cells) one seen before
  launch or during the arm makes the arm `VOID-CONTAMINATED`, which is not scored, like
  `FATAL-HARNESS`. The census is sampled, so a compile that fits between two samples is missed.
- **Guest-time cap ([#2003](https://github.com/khawkins98/NewSheep/issues/2003)).** `--guest-cap ticks:N` or `--guest-cap work:N` passes
  `NS_GUEST_CAP` to every arm, so the emulator ends itself (`[GUEST-CAP] REACHED`, then the clean
  CPU unwind) once guest Ticks at `0x16a`, or the [#1950](https://github.com/khawkins98/NewSheep/issues/1950) work counter, reaches N. `work` needs
  `NS_VIRT_TICK=icount` in every arm, set directly or by `--time-mode deterministic`, and is
  refused before any boot otherwise. An arm the cap
  ends is **scored** at the milestone it had reached: it is a guest outcome at a fixed guest
  point, not a timeout. The wall `--timeout` stays as the backstop, and an arm the wall ends is
  still `CENSORED` / `FATAL-HARNESS` as before. Every arm records `ended_by` (`ready-stop`,
  `guest-cap:ticks|work`, `host-fault`, `detlog-budget:records|work`, `wall-timeout`,
  `guest-exit`). A requested cap with no `[GUEST-CAP] ARMED` line is `FATAL-HARNESS`. Limits: a
  ticks cap is only as load-independent as the clock driving Ticks (host 60 Hz unless
  `NS_GUEST_CLOCK`/`NS_VIRT_TICK` pace it) and can overshoot by a tick or two; a work cap
  resolves to an `NS_VIRT_TICK` deadline poll and its unit is not equal work across lanes.
  `NS_GUEST_CAP` is a plain env, so `ss-slot-boot.sh --env NS_GUEST_CAP=work:N` gives any
  launcher the same stop; only `ns-load-ab` scores it.
- **SIGSTOP safety.** Every stop is followed by SIGCONT in a `finally`; `atexit` and
  SIGTERM/SIGINT/SIGHUP handlers repeat it; a guardian process SIGCONTs the lease-verified PID
  when the harness dies, including by SIGKILL; throttling ends 15 s before the wrapper timeout.
- `ns-load-ab throttle --label L --stop-ms 80 --run-ms 20 --after marker:sel7 --max-s 350`
  is the standalone [#1608](https://github.com/khawkins98/NewSheep/issues/1608) stimulus (a port of `i1608-load-repro-20260916/throttle.py`), and
  `ns-load-ab classify <boot.log>...` scores retained logs offline.

**Limits.** SIGSTOP also stops the emulator's host threads (tick, pump, audio), so it is not a
model of CPU contention alone. A stressor that did not bite looks like a pass unless `bite=` is
set. With the host tick thread, ticks-at-`[READY]` is host-paced and tracks elapsed wall time, so
it is expected to move under load until the guest clock is paced by CPU work ([#1981](https://github.com/khawkins98/NewSheep/issues/1981)). Tests:
`test_ns_load_ab.py` (classifier fixtures excerpted from retained logs, lock, lease binding,
verdicts, and stressor lifecycle including a SIGKILLed harness).

## Setup / launch — the `sheep` front door ([#355](https://github.com/khawkins98/NewSheep/issues/355))

`sheep` is the one entry point for getting a tree able to boot and then booting it. It **wraps**
`ss-slot-boot.sh` rather than replacing it, so the slot protocol stays authoritative and every
existing `ss-slot-boot.sh --profile X` invocation is unchanged.

| Command | Does |
|---|---|
| `sheep doctor [--deep] [--fix] [--require SCOPE]` | **THE readiness report — one tool, two modes** (there is no second doctor). Configure state, build freshness, Homebrew dylibs, every declared asset, prefs, GUI session, frontend toolchain, **the e2e harness's own venv + `e2e/assets/` slots + hfsutils + the native NVRAM creator (`nvram-creator`, [#3422](https://github.com/khawkins98/NewSheep/issues/3422))**, and **which test tiers this machine can run** (smoke / e2e / golden path / variations, [#830](https://github.com/khawkins98/NewSheep/issues/830)). Each failure prints its remedy. `--deep` md5s the big assets too. Scope + exit code: see below. |
| `sheep doctor --fix` | The **setup** mode: the same checks, plus the interactive remediation — offers to symlink a ROM/ISO/disk it finds under `/Users/Shared/macemu`, `~/Downloads`, `~/Documents` into `SheepShaver/e2e/assets/`. **May modify the filesystem, and says so before it does.** Never acts without an explicit answer; with no tty (or at end of input) it prints the candidates and skips the prompt, so CI cannot hang. It **never replaces an existing real file or directory** — only its own symlinks, or an empty slot — and it does not offer a link a stale `$NS_E2E_*` override would defeat. When `nvram-creator` is missing or stale and pnpm + cargo are present, it also offers (again only on an explicit `y`) to run `pnpm install --frozen-lockfile` and `make -C SheepShaver nvram-creator`. `make e2e-setup` = `sheep doctor --fix --require e2e`. |
| `sheep setup` | Stages assets (offers to link size-matching candidates found under `/Users/Shared/macemu`, `~/Downloads`, `~/Documents`, at most three levels deep and 30 s in total; only the supported 9.2.2 path's assets unless `--advanced` is given) and, when the OldWorld assets resolve, writes an 8.6 `~/.sheepshaver_prefs` for a direct `./SheepShaver` launch (the advanced OldWorld path; the supported 9.2.2 path through `sheep boot` never reads that file). Without the OldWorld assets it skips the prefs and succeeds when the 9.2.2 installer resolves. Will **not** overwrite an existing `~/.sheepshaver_prefs` without `--force`, and backs it up when it does. |
| `sheep boot` | **The supported default.** With no profile, medium, ROM or custom input, attach the pinned universal Mac OS 9.2.2 installer (`iso-922`) read-only, exactly as `--optical` would, and select its v02.28 ROM (`newworld-native-product-v0228`). A missing `iso-922` refuses with its remedy rather than falling back. |
| `sheep boot --profile P [--media IMAGE]` | Explicit pinned/custom recipe; its ROM/prefs authority stays unchanged. Compatibility path: preflight → prepare a disposable ATA image → `ss-slot-boot.sh` → verdict. `--media` accepts bare HFS, an APM Mac CD/ISO, or an existing ATA image; it never modifies the source and cleans up its derived file. |
| `sheep boot --optical ISO --target DISK` | Ordinary native install path: derive the selected exact admitted ROM from the selected optical image, then attach verified 2,048-byte CD/APM media read-only through ATAPI and the writable sector-aligned target as persistent ATA device 1. Neither input is wrapped or copied. |
| `sheep boot --system DISK` | Ordinary native installed/repair path: derive the selected exact admitted ROM from the selected system disk, then require a writable ATA/APM system disk with `Apple_Driver_ATA`, then attach it persistently as ATA device 0 with no optical media. A system disk (or `preflight --import-source`) carrying a stale generated ATA driver is refused; see the next row. |
| `sheep boot --system DISK --exchange XDISK` | Also attach a formatted writable ATA/APM HFS or HFS+ exchange disk as ATA device 1 (no optical media). **Stale generated driver ([#58](https://github.com/khawkins98/SheepStation/issues/58)):** an exchange or system disk whose ATA driver is exactly what `refresh-driver --if-needed` would change is refused before launch (exit 2), read-only. Measured with driver identity `bdc8c141…`: an exchange disk was never mounted (#58), and on 2026-12-11 (build `b01f7f4c`, `newworld-native-product-v0228`, `--system`, `rom=v02.28`, 360 s) a system disk stopped at the blinking-? disk icon while the same disk after `refresh-driver` booted 9.2.2 to Finder. The other refreshable identities are refused by the same rule but are unmeasured. The refusal prints the copy-only recovery, `<this sheep> media refresh-driver DISK -o DISK-refreshed.dsk`; use the copy from then on (a refreshed system disk keeps every file). The original is never rewritten. A last stderr line `sheep-refusal: {"code": "stale-ata-driver", "role": …, "path": …, "recovery": …}` is the stable contract for programs; the prose above it may change. An `unknown-generated` driver is not refused: it attaches with a `sheep: warning:` line plus `sheep-warning: {"code": "unknown-generated-ata-driver", "role": …, "path": …, "sha256": …}` ([#70](https://github.com/khawkins98/SheepStation/issues/70)); Apple and third-party drivers stay silent. `--env NS_M18_ATA_IMAGE=…` (the e2e graft path) bypasses `--system`, so it is judged there too: since #70 stage 3 migrated the stale bench asset, a stale driver is refused (`sheep-refusal` code `stale-ata-driver`, role `manual-ata`). The same rule judges a locked profile-ready `--media` image (copied byte-for-byte; role `media`; other `--media` inputs are re-wrapped with the current driver), a profile `ATA_IMAGE` asset (role `asset`) and `--target` (role `target`; a blank target has no driver and passes). Two downgrades to the tagged `sheep-warning` apply to every role: a requested snapshot restore (`NS_RESTORE_SNAPSHOT` naming an existing path, via `--env`, forwarded `--setenv` or the environment; the restored RAM already holds the driver) and `NS_E2E_ALLOW_STALE_ATA_DRIVER=1` exported in the environment (not `--env`). `ss-slot-boot.sh --setenv` and `NS_M18_ATA_SLAVE_IMAGE` stay unchecked research paths. New Classic profiles (`NS_II_BOOT_DISK_HLE=1`) skip the system-disk check because they never load the disk's ATA driver; the effective value counts, so a user `--env NS_II_BOOT_DISK_HLE=0` re-enables it and `=1` cannot exempt a native profile. `sheep preflight --optical ISO --system DISK --disc-insert` (preflight-only; the app's Insert Disc) skips only the system-disk driver judgement, because that disk's own launch path already made it. |
| `sheep media inspect IMAGE` | Identify bare HFS vs APM CD vs APM ATA; report the selected HFS partition, volume/blessing, lock state, and whether wrapping is needed. With an ATA driver it also reports its identity (`driver_state` in `--json`: `current`, `stale`, `unknown-generated` (SheepStation clean-room provenance proven but the hash is neither current nor a known older one) or `unmanaged` (Apple, third-party or non-generated); `null` without a driver; `driver_sha256` gives a generated driver's identity) and, when stale, the `refresh-driver` recovery command. |
| `sheep media wrap IMAGE -o ATA.dsk` | Persist the same donor-free ATA wrapper used by `boot --media`. Locked by default; `--writable` is explicit. |
| `sheep media refresh-driver IMAGE -o UPDATED.dsk` | Copy an older generated ATA disk and replace only an exact known pre-[#526](https://github.com/khawkins98/NewSheep/issues/526) clean-room driver with the current payload. APFS uses a copy-on-write clone; the source is never opened writable, and unknown, proprietary, or checksum-invalid drivers are refused. `--if-needed` creates no output for a current driver and exits 3 for unmanaged media, for safe product migration callers. `sheep doctor` prints an `ata-driver:NAME` line for every resolved asset carrying a generated driver: a `stale` identity is FAIL for a supported asset and WARN for an advanced one (the wrong-file convention), with this command as the remedy; `unknown-generated` is WARN. Neither makes an advanced asset gate ([#70](https://github.com/khawkins98/SheepStation/issues/70)). |
| `sheep media create FILE --size 256M` | Create a sparse blank hardfile for Mac OS to initialise. It does not silently invent or format an HFS filesystem. |
| `sheep media graft SOURCE --target 512M -o OUT.dsk` | One-command installer + fresh-disk on-ramp ([#445](https://github.com/khawkins98/NewSheep/issues/445)/[#446](https://github.com/khawkins98/NewSheep/issues/446)): combines an install source (bare HFS, CD/ISO, or ATA image) and a target disk onto one bootable ATA device with two partitions. `--target` accepts a size (creates a blank hardfile for you, no separate `media create` call) or an existing image/hardfile path. Prints the `--env` flags for booting the installer, then the freshly-installed target. |
| `sheep profiles` | Every profile, grouped by support tier derived from its declared ROM asset (`sheeplib/profiles.py` `support_tier`), with inheritance, gate count, declared assets, assertions. |
| `sheep resolve NAME` | Print one asset's resolved path (for scripts and prefs templates). |

For `sheep doctor --require golden`, `golden-desktop` checks the current console user's
IORegistry lock flag. An explicitly locked desktop makes golden readiness UNMEASURED with
an unlock remedy before the GUI journey starts. Missing or ambiguous lock metadata is an
unmeasured advisory and does not block by itself. This point-in-time check does not establish
Console visibility or focus; the journey still measures those. Plain doctor and ordinary
guest boots do not acquire this additional requirement. ([#2456](https://github.com/khawkins98/NewSheep/issues/2456))

For ordinary standalone NewWorld boots, omit `--profile` and select a boot image:

```sh
SheepShaver/tools/sheep boot --optical /path/macos-922-uni.iso
SheepShaver/tools/sheep boot --system /path/installed-922.dsk
SheepShaver/tools/sheep boot --media /path/prepared-ata6.dsk
```

The launcher reads the blessed System Folder's exact admitted v02.24, v02.27
or v02.28 ROM, caches it,
and chooses its matching native or compatibility product profile. It needs no separately
staged ROM or Trampoline ELF. With `--system` plus `--optical`, the system disk supplies
ROM selection; the attached optical image does not. With `--optical` plus `--target`,
the optical image supplies it. Native system disks must have their single selected HFS
partition at physical APM index 6, matching the current product ATA bootpath. A physical
optical partition index is distinct from the modeled OFCI path index. Missing blessings,
ambiguous boot partitions and unsupported ROMs refuse
without a global ROM fallback. Automatic `--media` accepts a bootable physical CD or
prepared ATA disk whose selected HFS partition is physical APM index 6. An automatic
exact-family ATA6 launch makes a disposable byte-preserving copy, retaining its geometry and
guest writability. Bare/raw installed volumes, APM disks without ATA drivers, and other
partition indices refuse before ROM caching or media allocation; use a prepared ATA
`--system`/`--media` disk. Explicit profiles or manual ROM overrides retain the
historical adapter; bare installed-volume boots remain unqualified. This boundary does not
establish a repair of the observed bare-volume crash. The supported path is Mac OS 9.2.2 with its exact media-supplied v02.28 ROM.
Automatic v02.24/v02.27 selection is best effort, with incomplete lifecycle
qualification; a natural matched-media v02.27 pairing remains unestablished.
Other layouts are also best effort: the automatic refusals above remain in place.
Exact recognition and HOST selection controls do not qualify a guest lifecycle.

`--rom /path/ROM.rom` is an optional validated v02.24/v02.27/v02.28 override for these
ordinary media-selected launches. It records `rom-file` provenance, not a selected boot
partition. Existing single ROM asset environment selectors and `NS_SLOT_ROM` are also
explicit choices; conflicting or empty choices refuse. `--rom` cannot override an explicit
profile: select its pinned asset or prefs deliberately instead. Explicit `--profile` recipes,
including OldWorld recipes that require a supplied ROM, retain their existing behavior.
A boot with no profile, medium, ROM or custom input boots the supported 9.2.2 installer
(`iso-922`) through this same path ([#2503](https://github.com/khawkins98/NewSheep/issues/2503)). A profile-less boot that supplies custom inputs
without a medium (`--env`, `--target` alone, forwarded emulator options, or ROM/medium
environment selectors) is refused with a one-line error ([#2939](https://github.com/khawkins98/NewSheep/issues/2939); it used to fall back to the
`heavy-finder` recipe); name `--profile` explicitly for any diagnostic.

`preflight` uses the same selection policy. Ordinary launches accept the typed label,
timeout and GUI options plus forwarded `--slot N` (0..15), `--quiet` and `--dry-run`.
Custom `--env`, prefs, config and other forwarded emulator options require an explicit
profile, so an unknown option cannot replace the ROM or selected medium after preflight.
Ambient engine (`NS_SLOT_BINARY`), source/bootpath/Trampoline, packet-drive placement,
secondary ATA and USB mass-storage image overrides also require an explicit profile.
Ordinary launches use this checkout's measured engine and their typed storage roles;
diagnostic observer variables remain available.

For SheepStation's copy-before-use import, `sheep preflight --import-source DISK`
checks a readable ATA/APM system image with an unlocked system partition, retaining
the ROM and profile checks. This selector is preflight-only and cannot be passed to
`boot` or combined with launch storage. A host read-only original is valid input;
the app verifies its managed copy and makes only that copy writable before publishing
it. Ordinary `--system`, `--target` and `--exchange` still require writable files.

The actual launch/lease explicitly declares the one selected family cache key and one
`NS_SHEEP_BOOT_ROM_BINDING_B64` token, bounded to
16 KiB. Its URL-safe base64 decodes to JSON schema `standalone-media-rom/1`: `role`,
original `selection`, actual launched-volume `actual_selection`, and `launch_source`.
Selections retain the source stat identity, ROM/cache identity, catalog location and literal
outer partition index/offset/size. Bare-volume geometry is offset zero and whole-file size;
manual ROM geometry is null. This records extraction, not a guest boot witness. Compatibility
launches verify the generated copy's matching ROM before starting. Authentic guest Restart
runs in-process (same PID, [#3360](https://github.com/khawkins98/NewSheep/issues/3360)) without relaunching the emulator. These defaults do not establish
additional family, VM-on, graphics or full lifecycle qualification.

The two memorable product gates are `make -C SheepShaver e2e-smoke` (assets-free, approximately one
minute, including all three packaged surface-tour states) and `make -C SheepShaver e2e-golden-path`
(the assetful Mac OS 9.2 lifecycle through the Console). The complete tier table, including what a
green run does *not* establish, lives in [`docs/TESTING.md`](../../docs/TESTING.md#test-tiers).
| `sheep baseline [--json] [--output FILE]` | Validate the committed [#381](https://github.com/khawkins98/NewSheep/issues/381) NewWorld support envelope and measure full SHA-256 profile/ROM/media/build/host evidence. No proprietary bytes or absolute asset paths enter the artifact. |
| `sheep reap [--all]` | Passthrough to `ss-reap.sh`. <!-- docs-safety-ok: reference doc listing the passthrough signature, not an instruction to run --all --> |

**Scope tags and what the exit code means.** Every finding is tagged with what it is needed FOR, so
a reader can see at a glance which ones block the thing *they* want to do:

* `[build]` — the tree itself: configured, built, fresh, linked dylibs on disk. Gates in **both**
  modes; nothing works without it.
* `[boot]` — blocks booting this tree at all (prefs, the pinned `assets.toml` manifest). **These
  decide `sheep doctor`'s exit code**, the question it has always answered. A warn-level finding
  never makes it exit 1 when the boot it advertises would actually work.
* `[e2e]` — blocks `make e2e` / `make e2e-bench` only. Reported in full (with its remedy), but not
  fatal: a developer who never runs that harness must not be told their tree is broken because it
  lacks the harness's venv. `sheep doctor --require e2e` — i.e. `make e2e-setup`, where the harness
  is precisely what you are setting up — makes them gate too.

`--require e2e` **narrows**: it gates `[build]` + `[e2e]` and *not* `[boot]`. `make e2e-setup` must
not fail because a proprietary boot asset is missing — the harness never opens `assets.toml`, it
resolves its own `e2e/assets/` slots — and an e2e user cannot act on "extract a Mac OS ROM from a
Power Mac". Both modes still print every failure and its remedy; only the exit code differs.

`assets.toml` declares every proprietary input once (role, staging filename, env overrides, identity,
legacy paths, how to acquire); `sheeplib/` holds the resolver, the profile reader, preflight, and the
readiness modules: `readiness.py` (build / dylibs / GUI session) and `readiness_e2e.py` (the e2e
harness's venv, its `e2e/assets/` slots, hfsutils). Both are pure — they return `Check` objects and
print nothing — so the report is a rendering, not a second opinion.
`e2e/tests/test_readiness_shared.py` (`make e2e-test`) fails if `sheep` starts deriving one of those
facts on its own, if a second doctor reappears, if `make e2e-setup` stops routing to `sheep doctor`,
or if the exit-code model above changes.
Prefs templates reference assets as **`@asset:NAME@`**, expanded when the template is rendered
([#361](https://github.com/khawkins98/NewSheep/issues/361)), so a template works on any machine rather than pinning one person's paths.
Resolution order: explicit env → repo-root `assets/` → `~/.config/sheep/assets.toml` → the legacy
`/Users/Shared/macemu/` paths (still honoured, so nothing that worked before breaks).
Offline tests: `make -C .. test-sheep` (also runs `test_apm_tool.py`), CI: `.github/workflows/tool-tests.yml`.

From `SheepShaver/`: `make doctor` / `make setup` / `make boot` are aliases (`make boot` is
therefore the supported 9.2.2 default above).

## Boot / run (slot protocol — never `pkill`)

`ss-slot-boot.sh` (leased, isolated boots; `--print-resolved` prints the resolved launch config
without booting, `--dry-run[=DIR]` writes the per-run **launch record** without a lease or an
emulator ([#1362](https://github.com/khawkins98/NewSheep/issues/1362)), `INHERIT=` lets a profile build on another) · `ss-reap.sh` (lease-aware cleanup; **`--list` is the read-only census** of what is running on a shared host and whose it is, [#1349](https://github.com/khawkins98/NewSheep/issues/1349)) ·
`README-slots.md` · `fleet-boot.py` (`README-fleet-boot.md`, parallel boot fleet) ·
`boot-progress.sh` · `boot-signature.sh` (**"same code?" — `--compare RUN_A RUN_B` compares repository sources from `src_tree_scope` + `src_tree_hash`; different scopes are UNKNOWN, never inferred from `binary_md5`: four md5s exist for one source tree, [#1351](https://github.com/khawkins98/NewSheep/issues/1351)/[#1357](https://github.com/khawkins98/NewSheep/issues/1357); `SAME BUILD` compares `binary_build_id`, [#1957](https://github.com/khawkins98/NewSheep/issues/1957)**) · `build-identity` (**path-independent `macho-loaded-v1` hash of what dyld loads; matches a rebuild in another checkout directory where `sha256` cannot, [#1957](https://github.com/khawkins98/NewSheep/issues/1957) -- see README-slots**) ·
`check-build-fresh.sh` (mtime staleness guard; `--fix` rebuilds) · `boot-profiles/` ·
`prefs-templates/` · `preflight-landmarks.py` (landmark-ladder preflight) ·
`ss-shortboot.py` (bounded outcome-only VM boot; [`README-shortboot.md`](README-shortboot.md)).

For NewWorld profiles that enable `NS_M18_DISK_SERVE`, `sheep` requires a declared disk/ISO
asset or caller-supplied `--media`, `--optical`, `--system`, or explicit medium environment.
It passes that same selected medium as `NS_M18_DISK_ISO`; there is no implicit 9.2.1 OF-disk
fallback. A missing medium is a preflight error, not a boot of a different System ([#975](https://github.com/khawkins98/NewSheep/issues/975)).

**The diagnostic boots-to-Finder recipe is `heavy-finder`** (pinned 2026-07-23, [#324](https://github.com/khawkins98/NewSheep/issues/324)/[#326](https://github.com/khawkins98/NewSheep/issues/326); the
9.2.1 HEAVY rig on the v02.27 ROM, an advanced option rather than the supported 9.2.2 path):
`sheep boot --profile heavy-finder`, or by hand with `ss-slot-boot.sh --profile heavy-finder --env
'NS_M18_ATA_IMAGE=/abs/path/to/a/writable/copy.dsk'`. Full runbook:
`../../docs/newworld-boot/HEAVY-BOOT-GUIDE.md`.

For the [#316](https://github.com/khawkins98/NewSheep/issues/316) all-guest KeyLargo AddBus acceptance, use
`ss-slot-boot.sh --profile heavy-ata-aim-addbus` with a locked APM image on fd 9. The profile
forces the [#350](https://github.com/khawkins98/NewSheep/issues/350) notification HLE off and requires the canonical relocated V=P repair, the guest
`NativeATAMgr` PB `v2/0x93` call, ordered `IDENTIFY -> 0x91 -> READ`, a `'BD'` drive-8 VCB,
and Finder. The retired host scheduler and `driver-ist` materializer are not part of this profile.

`craft-bootable-ata-disk.py --hfs BARE.dsk --out BOOT.dsk` — makes a **bootable APM ATA disk**
without proprietary disk-driver bytes. It wraps the HFS bytes unchanged with a generated DDM/APM
and SheepStation's reproducibly assembled clean-room 68k `.ATADisk`; output is locked by default for
the Mac OS 9.2.1 original-media gate. The historical `--driver-donor` / `--hfs-donor` raw-splice
mode remains only for reproducing the s418 experiment. Point `NS_M18_ATA_IMAGE` at a scratch copy
on `heavy-ata-aim-addbus`; [#365](https://github.com/khawkins98/NewSheep/issues/365) live acceptance reaches a genuine drive-8/refnum--54 boot VCB and
Finder through guest `.ATALoad`, NativeATAMgr AddBus, ATA I/O, DriverRegister, and `_AddDrive`.
Method, provenance, and evidence: `docs/newworld-boot/BOOT-MEDIA-FORMATS.md`.

For ordinary use prefer `sheep media wrap SOURCE --output BOOT.dsk`, which accepts both
bare HFS and the boot HFS inside an APM Mac CD. `sheep boot --profile P --media SOURCE` performs the same
adaptation transiently and removes it after the boot.

**I have a bare-HFS image and want a writable volume on the faithful ATA path** →
`apm-tool graft` (`SheepShaver/tools/apm-tool`, built on the shared library `apm.py`) adds it
as an additional writable `Apple_HFS` partition on an APM disk you already boot from — no
proprietary driver donor (`info` / `set-status` verbs too; design + donor-free finding:
`docs/archive/2026-07/superpowers/specs/2026-07-23-apm-tool-design.md`; graft→writable-DQE registration is
live-confirmed ([#325](https://github.com/khawkins98/NewSheep/issues/325), grafted partition → 2nd writable DQE, survives to Finder). NewWorld now
posts the normal media event for a recognized, unmounted sibling DQE ([#332](https://github.com/khawkins98/NewSheep/issues/332)), so the guest
File Manager creates the second VCB and the volume auto-mounts; no VCB or filesystem state is
host-synthesized. This is an interim HLE semantic model, not the oracle's internal direct-link
producer. [#316](https://github.com/khawkins98/NewSheep/issues/316) retired host-scheduled AddBus, but a three-volume A/B proved that all-guest AddBus
still mounts only the boot VCB; retirement now requires the guest's sibling-announce tail.
The verified model is default-on for NewWorld;
`NS_M18_NW_DISK_AUTOMOUNT=0` retains the pre-fix path for differential testing. Boot-disk
authoring remains `craft-bootable-ata-disk.py`; its primary path is now donor-free.

## Probe targeting / classify / analyze

`classify-probe-target.py` (68k-vs-PPC gatekeeper — single ROM address, first 3 insns, from a ROM dump) ·
`dis68k.py` (**disassemble a whole 68k region** — either the words captured by `NS_M18_PAGED_READ` in a
boot.log, `--log <run>/boot.log --start 0xADDR`, i.e. **live RAM** that `classify-probe-target` can't read;
or a raw `NS_DUMP_ROM` binary, `--bin rom.bin --base 0x50000000 --start 0xADDR`. ⚠ `r24` from the watch/systraj
is a FETCH addr = instruction leader **+2** — see `ss-r24-leaders.py` before naming an instruction) ·
`ss-callsite.py` · `jit-analyze.py` (diag/ring/hot log
analysis) · `mac-trap-name.py` (classic 68k A-trap
number → name; `make -C SheepShaver test-mac-trap-name`) · `env-audit.py` — note this is an **offline
NameRegistry demand report**, not a
gate/env sanity checker (the old one-liner here mis-described it).

## JIT correctness / opcodes

`jit-diff-sweep.py` (differential op-sweep + auto-referee) · `altivec-xo-audit.py` · `zone_decode.py`.

`canonical-block-extent.py` — **[#1166](https://github.com/khawkins98/NewSheep/issues/1166), zero-boot**: mirrors `canonical_successor_is_safe()` / `canonical_scalar_shape()` and reports the mean canonical-lane block length under today's whitelist vs the R1 proposal (join the two FAST arms of `emit_canonical_scalar_terminator()`). STATIC and uniform-entry — **the ratio is the transferable quantity, the absolutes are not the lane's measured 1.40 insns/dispatch**. `--self-test`. See `../../docs/archive/2026-11/newworld-boot/I1166-LANE-DEMOTION-COST.md`.

## Arena / memory / heap audit

`ss-arena-audit.py` (`README-arena-audit.md`) · `ss-corruption-scan.py` (`README-corruption-scan.md`) ·
`README-mmtrack.md` (+ `qemu-mmtrack-plugin.c`) · `ss-heap-soak.sh` · `ss-poke-census.py` (poke-ledger
audit) · `ss-nr-walk.py` (read-only, heuristic EMDN/EMPN NameRegistry walker for
RAM dumps; configurable guest base and node-name filters).

**Offline VM / page-table forensics** (salvaged from `agent/1151-offlineforensics` `88aeb4966` —
see `../../docs/newworld-boot/SALVAGE-INDEX.md`):

| Tool | What it does |
|---|---|
| `ss-pteg-scan.py` | **"Is this actually a hashed page table?"** — PTEG-index containment test, self-validating, needs no external ground truth. Checks that every valid PTE lives in the PTEG its own VSID/API hash to; the free low 10 bits of the page index cover hash bits 0..9 exactly once, so the test reduces to a popcount(htabmask)-bit comparison. Random data passes ~3.1% (32768 PTEGs) or ~1.6% (65536); a genuine table passes 100%. |

## CFM / OpenFirmware / parcels / ROM

`cfm-contract-gate.sh` (the CFM-publish arbiter) · `of-diff.py` (`make of-audit`) · `extract-toolbox-parcels.py` ·
`parcel-census.py` (**"is there a ROM parcel for device X?"** — walks the `prcl` chain and prints every
parcel's type/flags/device-match key. Answer for 9.0.1: 28 parcels, 23 device-matched, and **no USB one**
— see `docs/newworld-boot/USB-OHCI.md`. Check here before planning any
"let the ROM's `0x500014e0` matcher find it" route) ·
`gen_min_ndrv.py` · `rom-patch-sizing.py` · `rom-from-media.py` (stdlib-only, read-only extraction
of a NewWorld `tbxi`/`chrp` ROM data fork from classic-HFS media, including physical extents;
HFS+ is detected but unsupported) · `../rom-inspect/rom-inspect` (shared ROM decoder/type
detector; `--compat-plan` runs [#391](https://github.com/khawkins98/NewSheep/issues/391)'s mutation-free 87-site stage-2 plan, including the
IRQ-consume-on NewWorld `patch_nanokernel()`, parcels `patch_nanokernel_boot()`, and active
NewWorld `patch_68k_emul()` and `patch_68k()` phases, derives
the Trampoline launch ABI, and refuses unknown/occupied/overlapping writes. Its postimages are the
sealed per-ROM transaction. Normal exact v02.24/v02.27/v02.28 `PatchROM()` startup consumes that private result;
the inspector remains offline and explicitly does **not** claim later-scaffolding compatibility or
a boot verdict).
The asset-free planner gate is `make test-rom-compat-plan`.

## Instrument trustworthiness (added 2026-09-02, [#1151](https://github.com/khawkins98/NewSheep/issues/1151))

On 2026-09-02 one session retracted roughly twenty claims; about two thirds because an
**instrument measured something other than what its consumers believed**. These make that
class structurally harder. They add no new observation — they audit the tools and the
in-emulator instruments already here.

| Tool | What it does | What it would have caught |
|---|---|---|
| `lane-visibility-audit.py` (+ `lane-visibility.json`, `lane_source_model.py`) | **DERIVES from `ppc-cpu.cpp`** which of the **five dispatcher lanes** each instrument has call sites in, the REAL enclosing function of every indirect site (transitively -- `hosted_by` is a CHECKED ASSERTION, not an input), whether each site sits inside an `ns_m18_block_observers_armed()` bank, and each site's enclosing `if` preconditions. Records **per call site**, so an instrument with one blind and one surviving path can say so. Diffs that against the checked-in declaration and **exits 1 on drift, 2 on a structural failure**. FAILS on an instrument-shaped symbol in none of `instruments`/`not_instruments`/`unreviewed`; prints the UNVERIFIED rows and the unreviewed backlog on every run. `--emit` regenerates the DIAGNOSTICS table, `--show NAME` dumps one symbol, `--triage` lists the backlog. Mutation-tested by `lane-visibility-audit-test.py` (KILLED / SURVIVED / STRUCTURAL / BROKEN); unit-tested by `test_lane_visibility_audit.py`. | `[PROGRESS hwm]` read as a progress score when it is legacy-JIT-lane-only; the ~20 instruments sharing that blind bank; `NS_M18_REACH` documented as a flat post-publish survivor when its interp-lane site is gated on `other_scope`; **`NS_M18_SYSTRAJ` declared as hosted by `probe68k_state()` and observers-gated -- both wrong, and v1 stayed green through it**; **`r24stream_emit` entirely undeclared because v1's discovery predicate was a name-prefix list**. |
| Historical [tool-path checker](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/tools/check_doc_tool_paths.py) (with [unit test](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/tools/test_check_doc_tool_paths.py)) | **Retired in the 2026-09 process freeze.** This historical checker resolved `tools/...` paths named in non-archived docs and reported missing, ambiguous, or unqualified paths. It is retained as provenance, not a current runnable gate. | The four "tools referenced in DIAGNOSTICS.md that do not exist" — `m68k-dis.py`, `addr.py`, `kdp-layout.py`, `ring-walk.py`. **All four exist, at repo root.** It also found `jit-poll-weight.py`, which genuinely never existed, and `docs/AGENT-CONTEXT.md` pointing three tool paths at the wrong `tools/` root. |
| `../src/include/ns_instrument_guard.h` (tested by `src/machine/test_ns_instrument_guard`, mutation-tested by `instrument-guard-mutation.py`) | Six header-only guards an instrument opts into: **`Control`** (a positive control that renders `VOID: control never fired` *instead of* the number), **`read_u32_both`** (reads an EA through BOTH NATMEM and NATMEM_EMU, reports AGREE/DISAGREE, and REFUSES rather than returning 0 when a view is unmapped), **`Coverage`** (an instrument states the range it claims and the range its storage can hold, and the report always names what was EXCLUDED), **`Measure`** (THE ZERO RULE, made unavoidable: it exposes **no integer accessor for its count**, so `printf("%llu", m.hits())` does not compile and a bare number cannot be emitted without the liveness witness that qualifies it; a zero witness renders `NON-MEASUREMENT`), **`Bipartition`** (a two-way classifier that reports `DEGENERATE THRESHOLD` plus the observed range when 100% of observations land on one side), **`Arming`** (explicit owner-called `emit()` / `emit_receipts()` formats `ARMED` / `NOT-REQUESTED` / `UNARMABLE(reason)` / unresolved `NO RECEIPT`; registration alone emits nothing, and no global exit sweep is installed. Owners must report independently of the measured lane. Never-constructed lazy instruments are absent even from an explicit sweep; its unusable-count return is not an automatic run gate). | A confident wrong `0` from a census latched on the pre-VMInit 1:1 array; a "the handler has nothing to dispatch" read through the wrong view (the tell: the same zero on every arm, healthy included); `NS_VM_PAGE_CENSUS_TOUCH` printing "touched = 8 of 197,853" when its `RAMSize>>12` bitmap made 99.2% of those rows ineligible; `NS_M18_FRAME_WATCH_TOP=64` sitting BELOW the watched routine's own ~490-byte frame, so every observation classified DEEP and FOREGROUND printed a structural 0; a default-off gate silently unarmable, reported as "armed and inert" for three boots; the `'flmp'` observer whose arming precondition sat DOWNSTREAM of the park it was built to measure. |
| Historical [premise-gate checker](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/tools/check_doc_premises.py) (with [mutation harness](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-09-freeze/tools/check-doc-premises-mutation.py)) | **Retired in the 2026-09 process freeze.** This historical gate parsed the then-authoritative ledger, derived anchors (addresses, `$FE06`-style traps, symbol names) and 5-word runs from FALSIFIED/CLOSED/REFUTED rows, and reported non-archived Markdown paragraphs that reassembled one without nearby falsification vocabulary or row ID. It was a lexical matcher: paraphrase was its blind spot and it never checked reasoning. It is retained as provenance, not a current runnable gate; see [`docs/newworld-boot/I1151-PREMISE-GATE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-PREMISE-GATE.md). | The `1151-VMINIT-IS-LAST-68K-INSN` restatement: FALSIFIED, withdrawn, separately adjudicated and banked — then restated ~40 ticks later as "the standing [#1151](https://github.com/khawkins98/NewSheep/issues/1151) finding", citing the adjudication that killed it, through all four doc gates and into a coordinator briefing. Replayed verbatim as the harness's HISTORICAL case; the live corpus scan also found `I1151-68K-TAIL-TERMINAL-STATE.md`'s heading restating `1151-EE8E-NEVER-RETURNS`. |
| `../src/include/ns_arena_work.h` (tested by `src/machine/test_ns_arena_work`) | The **arena work counter**: four lanes (`legacy-blocks`, `ijit-dispatch`, `arena-insn`, `interp-insn`) with **units declared and never summed**, each an `ns_instrument::Measure` whose witness is "one-second windows in which THIS lane advanced", each with its own coverage denominator. A blind lane renders `NON-MEASUREMENT` rather than `0`; a lane below 90% coverage has its whole-run rate labelled *not this lane's rate*; with more than one live lane the receipt refuses to name a single dose. **Always on, no env gate** — deliberately, so a run cannot be a silent non-measurement. Cost is measured against a subtracted empty-loop baseline and the build gate fails above 5 ns/tick. | `[RATE-HEALTH] overall_blocks_per_s` reading a lane the guest **left** at the VM-shadow publish: it was in view for **4 of 147** one-second windows and read within **1.03x** across a gate ladder the new `arena-insn/s` separates **36.19x**. |
| `../src/include/ns_exit_dumps.h` + `src/machine/ns_exit_dumps.cpp` (tested by `src/machine/test_ns_exit_dumps`) | The **exit-dump census**. Interposes `atexit` for the emulator's own objects, records every registration in an ORDERED table, and on the `_exit()` bypass path RUNS the pre-barrier set by hand — naming each handler before it runs it — then prints `[DUMP-REGISTRY] census ... intercepted/pre_barrier/rescued/no_rescue/overflow`. `SDL_Quit` stays skipped **structurally** (its code is in the SDL dylib, and the rescue only runs handlers in our own image) and is still named as `held`, so the skip is on the record. Register new dumps with `NS_EXIT_DUMP(fn)`. | `[DUMP-DONE]`'s `_exit()` discarding every earlier atexit handler: a lane's first smoke boot produced no receipt at all and looked healthy otherwise, and the `[CURSOR-LM]` probe lost its entire summary the same way. Measured before/after on a 40 s `heavy-finder` drain boot: `[ARM] NS_M18_DWELL_WORK` 0 lines → 1. |
| `instrument-guard-mutation.py` | Mutation harness for `ns_instrument_guard.h`. Four outcomes, never two: **NOCOMPILE** (the structural properties -- a bare count must be unprintable), **KILLED**, **SURVIVED** (a DOCUMENTED LIMIT, not a pass mark), **BROKEN**. Builds every case into a **fresh temp directory** and asserts the binary was absent before and present after. | A mutation harness that does not force a rebuild reports stale-binary noise that looks exactly like a test gap (cost a lane two passes, 2026-09-02). The standing documented limit: the guard cannot verify the witness is INDEPENDENT of the count. |

Retrofitted worked examples in `ppc-cpu.cpp`: the `[PROGRESS hwm]` atexit dump and the
`[REACH]` latch dump now state their own control and lane scope. Both use
already-maintained state — nothing was added to the hot path.

Run the current tool: `python3 SheepShaver/tools/lane-visibility-audit.py`. Unit test:
`python3 SheepShaver/tools/test_lane_visibility_audit.py`,
`make -C SheepShaver/src/machine check-portable` (the header).
The retired premise-gate and tool-path commands remain only in the linked archive and are not
part of the current tool suite.

## Regression gates

`drift-gates/` (OF-audit + poke-lint + CGRP gate; `make test-all`) ·
`check-build-fresh.sh` (stale-binary guard) ·
With `NS_SLOT_BINARY` pointing into another configured `SheepShaver/src/Unix` worktree,
the guard checks that binary against **its own** `src/` and `shared/` sources. A copied
binary without a recognizable source tree returns `UNMEASURED` (exit 3); `sheep`
reports a nonblocking warning, and the caller must retain that binary's build receipt.
Neither case uses the launcher's unrelated generated `config.h` to judge freshness.

`make -C ../src/machine check-portable` — **now distinguishes "tests failed" (exit 1) from
"nothing was measured" (exit 2).** A build/link failure, a missing binary, or a binary older
than the newest source prints a loud `NOT A TEST RESULT` banner instead of letting a reader
take the last line as green (two lanes did exactly that on 2026-09-02 after a cherry-pick left
`ns_m18_vm_lane_force_armed` undefined). Stale binaries — this Makefile does not track header
deps — are deleted and rebuilt once automatically, then re-checked. · `check-addresses-tsv.sh`
(runs `<repo-root>/tools/check_addresses_tsv.py`: validates `docs/newworld-boot/addresses.tsv`, the generated
cross-section and `.inc`, and compiles the real `ns_m18_symbolize()` resolver against the 50 pinned
pre-migration symbols; from repo root run `make -C SheepShaver check-addresses-tsv`).
Restored for [#1394](https://github.com/khawkins98/NewSheep/issues/1394) with `make -C SheepShaver test-addresses-tsv` regression controls in tool CI;
this offline check does not authenticate run-specific heap identities. · `cfm-contract-gate.sh` ·
`check-docs-safety.sh` (lints tracked, non-archived docs for a `pkill`/`killall` SheepShaver <!-- docs-safety-ok: describing the lint's own rule, not instructing the reader to pkill SheepShaver -->
instruction that could kill another agent's live run — exit 1 on any violation) ·
`make e2e-disk-repair` (two-arm gate for `NS_AUTO_CONFIRM_REPAIR`: a deliberately dirtied disk
with the feature on vs. off, so a passing clean-image run alone proves nothing; needs
`tools/prefs-templates/repair-e2e-86.prefs`).
The NewWorld visual lifecycle gate is `make e2e-newworld` (the behavior-level successor recommended
in [#2093](https://github.com/khawkins98/NewSheep/issues/2093) from a same-tip Finder PASS; it checks the Finder lifecycle, not the retired smoke's ring
marker, and does not establish same-arm equivalence) (profile `boot-profiles/newworld-e2e.profile`,
driver `e2e/run_newworld.py`). Use
`make e2e-newworld RUNS=3` for one stable-scenario median/MAD/range point;
transient ATA paths stay in literal BOOT-SIG provenance but are excluded from
the separate scenario key. Each single run also exports full-hash
`baseline-manifest.json`; a repeated batch writes one shared manifest but re-measures the
exact binary, media, assets, profile, source, host, and approved ambient selectors before
each child launch. The pinned release contract is `baselines/newworld-921.toml`; exact
compatibility-confirmation contracts for the v02.24 and v02.28 profiles live alongside it. The
artificial v02.13/9.2.1 cross-pair is a blocked research witness, not lifecycle evidence ([#1141](https://github.com/khawkins98/NewSheep/issues/1141)).
`sheep baseline` can inspect/export any of them without booting.

## Display / cursor over VNC

`ss-vmon-census.py census [--root D] [--since YYYY-MM-DD] [--tsv F]` / `ss-vmon-census.py classify RUN_DIR` — the **VM-on recipe-arm denominator** (FINDER-VM-ON-RECIPE §6.1). Admits a run only from pre-launch records (profile, ROM, prefs, private medium clone, env equal to profile + §1.3, 900 s cap, `--exclusive` lease, clean source) and §1.4's arm-time receipts; reads outcomes from in-band witnesses (`[SYSV]`, `[READY]`, the final `$AF0`, `SIGSEGV`, the exit record). Prints every exclusion and a per-binary and pooled `RATE` line; with nothing admitted it prints `REFUSED` and exits 3. Quote rates only as recipe §6.4 says. Tests: `test_vmon_census.py`.

`ss-visual-capture.py --label L --profile P --prefs T --out DIR [--schedule S] [--env K=V] [--env-file FILE] [--boot-arg=ARG] [--venv-python PYTHON]` — the **visual-evidence** instrument. It launches `sheep boot` and **pins its own slot run by the slot lease its own `sheep boot` process tree wrote ([#1936](https://github.com/khawkins98/NewSheep/issues/1936), PR [#1940](https://github.com/khawkins98/NewSheep/issues/1940)), never by label or recency** (`/tmp/ss-slots/` is shared across agents). A reused `--label` is therefore safe. The lease is re-checked around every frame. An identity refusal prints `[visual] FATAL-HARNESS: run identity refused: …`, retains no run record and exits `4`. Before [#1940](https://github.com/khawkins98/NewSheep/issues/1940) the tool matched by label: two stale same-label runs voided [#1760](https://github.com/khawkins98/NewSheep/issues/1760) Q1b, and one stale run was silently adopted as [#1882](https://github.com/khawkins98/NewSheep/issues/1882) phase-2d V's `boot.log`. Once pinned, it reads the per-slot `vncport`, and captures a PNG at each scheduled second, writing `manifest.json` with each frame's SHA-256 and a `changed_since_previous` flag. It reuses the e2e `sse2e.vnc.Vnc` client and calls only `capture()` — no input primitive is imported, so a run stays a clean observation. **The `--out` directory is self-contained by construction ([#1349](https://github.com/khawkins98/NewSheep/issues/1349)):** when the run ends the tool copies the slot run's `boot.log`, `jit_diag.log`, `launch`, `prefs` and `verdict` into it and records in `manifest.json` which ones it got — `boot.log` IS the measurement (the census lines, the witnesses, `[NW-VM-SHADOW]`), and it lives in a run directory the slot protocol prunes. `--no-retain-logs` opts out; a retention failure is recorded and never changes the `SCREEN-VERDICT` exit code. **Env:** `--env` takes ONE `KEY=VALUE` per flag (a value embedding a second `KEY=` is refused, because `sheep` relays each as a single variable); for many pairs use `--env-file FILE` (one pair per line, `#` comments, values verbatim, applied before `--env`). In zsh an unquoted `$E` holding `--env A=1 --env B=2` is one word, and the resulting "unrecognized arguments" error now names that cause ([#1608](https://github.com/khawkins98/NewSheep/issues/1608)).

`--venv-python PYTHON` re-executes the capture script under that executable after
CLI validation and before creating the output directory, resolving the profile or
launching the slot. The selected environment supplies capture dependencies and the
Python used for launcher/verdict subprocesses; it must contain vncdotool and Pillow.
The selector is consumed once, argument boundaries are preserved, and the selected
interpreter's exit status is retained. A missing, non-executable or empty selection
fails before a run starts. Omit it to use the current interpreter; alternatively
invoke the script directly with the prepared venv's Python. This is interpreter
selection, not dependency installation or a dependency preflight. Help/invalid CLI
requests can finish in the original interpreter without starting a capture.


Why it matters: a guest sitting on a modal dialog and a guest parked in the NanoKernel are INDISTINGUISHABLE under log-only instrumentation — neither emits `[READY]`. Make the schedule dense at the start: frames that change and then stop are the instrument proving itself on the very arm under test, which is how you separate "the guest rendered nothing" from "my capture failed". Run it with the e2e venv python (it needs `vncdotool` + Pillow).

`vnc-cursor-probe.py <port>` — asks our VNC server, at the RFB wire level, what it sends for the
cursor. **Use it whenever a cursor question involves a real client**, because the e2e harness
drives vncdotool, which never requests the cursor pseudo-encoding (`-239`) and is therefore
structurally blind to the negotiated path noVNC (and SheepStation) actually use. This client
negotiates `-239`/`-240`/`-232` explicitly and reports the rects that come back, including the
cursor's **hotspot** — worth reading, not just the count, since a top-left/hotspot mix-up renders
the pointer offset while every other signal still looks healthy ([#636](https://github.com/khawkins98/NewSheep/issues/636)/[#431](https://github.com/khawkins98/NewSheep/issues/431)). No dependencies.

Note a framebuffer diff is the WRONG instrument for a `hardcursor` session: the whole point of a
cursor plane is that the pointer is no longer in the framebuffer, so a correct implementation can
score 0 changed pixels. Use this probe, or the `[VNC-CURSOR]` atexit counters.

## Input latency / smoothness

`ss-input-latency.py <label> <binary> [K=V ...]` — boots NewWorld to a settled Finder, drives a
deterministic VNC mouse circle, and reports the input-path instruments: ADB service rate, mean/max
drain age + **late-frame fraction** (drains >= 16.7ms — the sound smoothness metric), the Cuda
autopoll skip split, per-SR-byte latency, and idle CPU over three steady-state windows. This is the
harness behind the [#416](https://github.com/khawkins98/NewSheep/issues/416)/[#420](https://github.com/khawkins98/NewSheep/issues/420)/[#424](https://github.com/khawkins98/NewSheep/issues/424)/[#426](https://github.com/khawkins98/NewSheep/issues/426) numbers, committed so they are reproducible rather than only
asserted. ⚠ It installs `<binary>` over `src/Unix/SheepShaver`, so when building A/B variants force
a relink (`rm -f src/Unix/SheepShaver`) and `cmp` them — overwriting the build output makes a later
`make` skip the relink and silently measure a stale binary.

It pins `--mousebus adb`. The `newworld-e2e` profile's default `mousebus=auto` selects the USB mouse
whenever NewWorld OHCI+HID is present, and then VNC motion never reaches ADB: an unpinned run printed
`[ADB-LAT] events=0` in every arm of the [#2048](https://github.com/khawkins98/NewSheep/issues/2048) clamp checks. The tool now exits 2 with
`UNMEASURED[label]` unless the boot log says `[input] mouse transport: adb` and `[ADB-LAT]` counted
events. Limit: it measures only the ADB path. No USB-side drain-age receipt exists, so it says nothing
about the USB pointer path NewWorld users get by default.

`ss-idle-cpu.py <label> <binary> [K=V ...]` — the **idle**-side sibling ([#421](https://github.com/khawkins98/NewSheep/issues/421)): boots to a settled
Finder and samples idle CPU over three consecutive 10s steady-state windows, plus the per-thread
split, then SIGTERMs so the atexit instruments dump. Deliberately drives no input — the other
harness's 20s mouse circle pollutes an idle measurement. Pair with `NS_IDLE_STAT=1` (idle-seam
outcome split) and `NS_INTERP_PCHIST=1` (top interpreted PCs) to attribute idle CPU; the same
stale-binary warning applies.

## Interrupt / S4 / intervention experiments

`s4-cgrp-experiment.sh` · `s4-chain-probe.py` · `ss-intervene.sh` (gated A/B intervention driver).

## Media, disk and HFS authoring

| Tool | What it does |
|---|---|
| `vm-pref-record.py IMAGE [--json]` | **Read the guest's VM on/off record off a 9.2.1 boot medium, read-only** (never mounts): `System Folder:Preferences:System Preferences` rsrc `'vm  '` 0 — flags bit0 = VM on, size, backing volume. Exit 3 = no record = guest default (ON when the System has `ptch` 420). This is where 9.2.1 keeps the Memory panel's choice (NOT PRAM); it is the engine-blind scorer for a medium's VM configuration. HFS+-in-wrapper images only. `docs/archive/2026-11/newworld-boot/I1151-VM-MEDIUM-SEPARATION.md`. |
| `make-blank-ata-disk.py` | Create an empty **writable** APM/ATA disk for the guest to install onto (the locked-boot-volume workaround for the `xboo` "original media" SysError `$76`, [#317](https://github.com/khawkins98/NewSheep/issues/317)). |
| `make-speedometer-disk.py` | Build a benchmark disk: a Mac OS boot volume + Speedometer 4.02, for per-subsystem scores instead of boot time as a throughput proxy. |
| `native-hfsplus.py` | Create and exclusively mount SheepStation's native **writable HFS+** media. The single product boundary around `hdiutil`; `sheep stage` and SheepStation call it directly. |
| `install-hfs-tree.py` | Install a host directory tree onto a raw HFS image without losing Mac forks (MacBinary II via hfsutils `hcopy -m`; expects `unar` xattrs). |
| `extract-hfsplus-resource.py` | Read-only, fail-closed extraction of one exact classic resource from a **stopped** raw HFS+ image. Accepts only a fully primary-extented resource fork. |
| `ns_hfs_disk_receipt.py` | Offline, read-only HFS+ disk-mutation receipt decoder. Reports structure and byte changes only — it has no acceptance/provider/File-Mapping verdict vocabulary, because those are runtime claims. |
| `ns_hfs_vm_off_delta.py` | Fail-closed raw-image gate for a four-endpoint HFS+ VM-Off disk delta; reparses and hashes every image itself (caller receipts are never authority). A PASS proves final state only, not agency or ordering. |
| `ata-driver/atadisk.s` | Source of the synthetic guest ATA disk driver (see `test_synthetic_ata_driver.py`). |

## Guest driver / firmware payload generators

| Tool | What it does |
|---|---|
| `gen_video_ndrv.py` | Generate SheepShaver's native display NDRV stub (policy and rendering stay in the host `VideoDoDriverIO`). |
| `extract-trampoline-elf.py` | Offline, reproducible twin of the emulator's own extractor (`src/machine/trampoline_loader.cpp`) — pull the PowerPC MacOS/Trampoline ELF payload out of a NewWorld ROM. |
| `guest-file-mapping-probe/` | In-guest File Mapping probe (C source, CMake, prefs, `receipt.py`) — see its own `README.md`. |
| `vm-shadow-alias-poc/` | Host-side aliasing proofs-of-concept for the VM shadow (`01-full-cover-alias.c`, `02-interior-alias-clean.c`). |

## QEMU oracle plugins and observer patches

Built and loaded by `qemu-rig.sh`; each is a **read-only TCG plugin** taking plugin args (not env
vars). Read the plugin header before citing a number — several carry explicit blindness notes.

| Plugin | Observes |
|---|---|
| `qemu-r24-plugin.c` | The 68k PC (`r24`) execution ring — the VA-independent 68k landmark oracle. Use this, never `pcs=`, for 68k landmarks. |
| `qemu-memwatch-traj-plugin.c` / `qemu-memwatch-arm-plugin.c` | Multi-range memory **trajectory** oracle; and its PC-triggered (armed) store/load variant. |
| `qemu-gestalt-observer-plugin.c` | Read-only `_Gestalt` (`$A1AD`) observer through the DR's register mapping; invokes no trap and changes no guest state. |
| `qemu-gsl-order-plugin.c` | Ordered `GetSharedLibrary` trace — the by-name CFM request *order* an aggregate census cannot give. |
| `qemu-lr-probe-plugin.c` / `qemu-r2-probe-plugin.c` | Capture `LR` (+`r2`/`r1`), or `r2` (TOC), at target PCs — names the runtime invoker of a fully dispatched CFM routine. |
| `qemu-h1-plugin.c` | S1 H1 differential: `mtsr`/`mtsrin` reload rate + EA distribution on a working Finder boot. |
| `qemu-wp4-program3-plugin.c` + `qemu-wp4-program3.py` | WP4 schema-3 program-vector supplier experiment (one illegal or privileged stimulus); see [`qemu-wp4-program3.md`](qemu-wp4-program3.md). |
| `qemu-final-selection-rom.h`, `qemu-final-selection-state.h`, `qemu-selector0-bridge-state.h` | Portable state machines shared by the rig, with `qemu-final-selection-rom-test.c`, `qemu-final-selection-state-test.c` and `qemu-selector0-bridge-state-test.c` as their self-tests; build with the tests, not standalone. |
| `qemu-observer-patches/` | Pinned QEMU source patches + `verify_qemu_observer_build.py` build receipt — see its `README.md`. |
| `qemu-922-installer-media.py` | Pinned 9.2.2 source ISO + v02.27 ROM admission for a **zero-input** QEMU copy-stage oracle. The rig makes a private COW CD, swaps and reads back the exact ROM, and pairs it with a private 4 GiB target clone at 256 MiB RAM. It does not drive Drive Setup or the installer. |

### 9.2.2 installer oracle preparation ([#2107](https://github.com/khawkins98/NewSheep/issues/2107))

The 9.2.2 golden install uses the v02.27 `9.0.1` ROM, 256 MiB RAM, and a fresh 4 GiB target. QEMU's `CD_IMAGE=` mode boots the CD's own ROM and cannot attach a writable target; the existing dual-media selector pins **9.2.1**. The new path preserves that selector and accepts a separate, exact 9.2.2 source ISO and ROM. A preflight can be run without creating media or starting QEMU:

```bash
python3 SheepShaver/tools/qemu-922-installer-media.py \
  --source-iso /path/to/macos-922-universal.iso \
  --rom '/Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom' \
  --target-source /path/to/private-4GiB-source.dsk
```

The source target must be a **regular 4,294,967,296-byte file** and its contents must be named in the experiment: a blank target and an already initialized target are different arms. The rig hashes and clones it into its own run directory; never pass a disk another guest is writing. Once a host boot slot is coordinated, the zero-input QEMU arm is:

```bash
QEMU_DISK_DERIVE=/path/to/private-4GiB-source.dsk \
QEMU_922_INSTALLER_ISO=/path/to/macos-922-universal.iso \
QEMU_922_ROM='/Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom' \
  SheepShaver/tools/qemu-rig.sh --rundir /tmp/q922-unique --timeout 120 \
  --ladder 30,60,90 --screendump-at 30,60,90 --qmp --vnc --quit
```

This command only boots and observes. `installer-922-media.json` pins both original hashes, the staged CD hash, and the ROM read-back; `derive-record.txt` binds the private CD and target clone to the exact composed QEMU command. The rig refuses a reused CD, a target of another size, or `QEMU_EXTRA_ARGS` in this initial mode. Review QMP frames and the `info qtree` device topology before admitting any UI action. Until a 9.2.2 visual manifest and a run bound QMP input controller exist, there is no same-arm copy-phase trajectory or `ss-trajdiff` verdict. QEMU remains a behavioral oracle; its MMIO addresses and dynamically loaded System RAM PCs are not portable SheepShaver identities.

## More analysis / adjudication

| Tool | What it does |
|---|---|
| `ss-systraj-setdiff.py` | **REPLICATED-SET** adjudicator for `NS_M18_SYSTRAJ` arms ([#1151](https://github.com/khawkins98/NewSheep/issues/1151)) — the set-membership complement to `ss-systraj-diff.py`'s ordered first-divergence view. |
| `compare_jit_phase_profiles.py` | Compare two *qualified, matched* JIT phase-profile snapshots. Descriptive attribution only: an address absent from a top-N list is **not** reported as zero executions, and a rate difference is not a cause. |
| `nk_dr_stack_transition_inventory.py` | Syntactic inventory of aligned PPC words in the hashed DR arena that can replace `r1` without consuming the old `r1`. A hit does not identify USP/ISP/MSP or a stack owner. |
| `ss-sfx-postmortem.py` | Decode a coherent [#888](https://github.com/khawkins98/NewSheep/issues/888) Deus Ex SFX queue capsule without inventing state; payload residue alone is not a writer. |
| `ss-rage128ps-game-census.py` (+ `ati-watch-select.py`, `ati-watch-hash.py`) | Drive an exact Rage128Ps game launch and report its terminal PM4 census; the watch selector publishes the manifest during the census's authenticated pause, and the hasher prints its canonical FNV-1a64 screenshot hash. |

## More gates and audits

| Tool | What it gates |
|---|---|
| `jit_dispatch_profile_gate.py` / `jit_indirect_profile_gate.py` | Validate `NS_JIT_PROFILE` through native-ABI and chained block execution ([#859](https://github.com/khawkins98/NewSheep/issues/859)); and the exact-PC indirect observer. |
| `<repo-root>/tools/external_control_receipt.py` | Run an external build/control command as explicit argv and retain a validated source/diff, binary, log, and terminal-status packet. An expected nonzero exit is recorded separately from the observed process result; validation checks packet consistency and makes no scientific PASS claim. |
| `rom_support_table_audit.py` | Keep the user-visible NewWorld ROM support list aligned with runtime identity. |
| `rom_write_site_audit.py` | No raw host writes to `ROMBaseHost`, `memcpy`, or trampoline helpers after the sealed transaction cutover in `PatchROM()`; pins the unknown-ROM refusal. |
| `test-rom-patch-parity.sh` | Compare the pinned ROM's private transaction against the four production `PatchROM` mutators it models ([#391](https://github.com/khawkins98/NewSheep/issues/391)). |
| `source_audit.py` | Fail-*explicit* helpers for tests that inspect product source: a moved subject reports that the subject disappeared, instead of a bare `ValueError` that reads as routine test maintenance ([#859](https://github.com/khawkins98/NewSheep/issues/859)). |
| `workload_inventory.py` | Validate the representative NewWorld workload inventory (no third-party modules); a `blocked` status requires a `tracker` issue and is labelled in the PASS line. |
| `sdl2-link-gate.sh` / `sdl2-link-freshness-test.sh` / `test-sdl2-finder-presentation.sh` | Secondary SDL2 backend: link gate, stale-link detector, and a full Finder presentation/lifecycle receipt (boot delegated to `e2e/run_newworld.py`). |
| `test-vde-guest-recovery.sh`, `test-vde-reconnect.sh` + `vde-guest-peer.cpp` (`README-vde-guest-recovery.md`) | [#891](https://github.com/khawkins98/NewSheep/issues/891) VDE guest-traffic qualification — a passive real-VDE peer at the switch boundary, because a host-side send says nothing about whether Mac OS authored a frame. |
| `hb-test.cpp` | Standalone regression test for `jit-heartbeat.hpp` warning rules (captures stderr — the diagnostic line *is* the contract). |
| `pef_traceback_scan.py` + `test_pef_traceback_scan.py` | Offline PowerPC PEF container / RAM-dump traceback-table scanner and address resolver (never mounts disk images; `SamwiseMerriadoc/Copland-Revamped` `cc3939ad` reference). |
| `fuzz/` (`fuzz_slirp_input.cpp`, `fuzz_lpd_control.cpp`, `fuzz_sheepssl_html.cpp`) | ASan + libFuzzer harnesses + seed corpora (`make -C SheepShaver build-fuzzers fuzz-smoke`; `SavantEnvs/macemu` `274123c42c` reference). |

Synthetic example from the repository root; exit 3 belongs to the child control and is retained
rather than becoming the runner's scientific verdict:

```sh
packet=$(mktemp -d /tmp/ns-external-control.XXXXXX)
python3 tools/external_control_receipt.py run --output "$packet" \
  --source tools/external_control_receipt.py \
  --run-argv '["python3","-c","raise SystemExit(3)"]' --expected-run-exit 3
python3 tools/external_control_receipt.py validate "$packet"
```

The validator reports internal packet consistency only. Use an unused output directory outside
the checkout; interruption cleanup covers children that stay in the phase's created process group.

## Misc

`gdbcli.py` · `nw-northstar.sh` ·
`nk_dr_seam_manifest.py` + [`nk-dr-seams/`](nk-dr-seams/README.md) (strict,
versioned NanoKernel/DR semantic adapter and portable-oracle contract) ·
`oracle-corpus/` (recorded oracle traces) · `README-pathdiff.md` (the 68k-PC path-differ's own
deep doc) · `fixtures/`, `testdata/`, `baselines/`, `landmarks/`, `prefs-templates/`,
`drift-gates/`, `boot-profiles/`, `oracle-corpus/` and the loose data files
(`store-s-cell-map.json`, `ata-irq-oracle.trace-events`, `atapi-trace-events.txt`) are
**data and fixtures, not tools**.

**Tests for the tools themselves** — every `test_*.py` in this directory (offline, stdlib
`unittest`, no assets/GUI). Run the whole set with `make -C .. test-sheep`; CI runs
`.github/workflows/tool-tests.yml`. They are deliberately **not** enumerated here: an
enumeration of ~140 files decays into a false absence the moment one is added, and the glob is
the honest statement. To find the test for a tool, look for `test_<tool_name>.py`.

---
**Maintainers:** when you add a tool, add one row here — this file is the index a fresh agent/dev reads
first. Per-tool deep docs stay in `README-<tool>.md`; env knobs in `../docs/DIAGNOSTICS.md`. Linked from
[`../../CONTRIBUTING.md`](../../CONTRIBUTING.md) and
[`../../docs/dev/AGENT-CONTEXT.md`](../../docs/dev/AGENT-CONTEXT.md).

**What "single source of truth" means here, exactly:** every *script* in this directory is named
on this page. Its `test_*.py` unit tests and its data/fixture files are covered by the two
explicit glob rows in **Misc** rather than one row each. Nothing else is omitted — if you find a
script that is not here, that is a bug in this page, not a tool you should rebuild.

## W3 ownership markers
<!-- W3:OWNER fact=TOOLS-README key=route:KipOb3RoaW5nIHdvcmtzIHlldCAvIGZyZXNoIGNsb25lIC8gbmV3IG1hY2hpbmUqKg -->
<!-- W3:OWNER fact=TOOLS-README key=route:KioiSnVzdCBib290IGl0IHRvIGEgOS4yLjEgRmluZGVyIioq -->
<!-- W3:OWNER fact=TOOLS-README key=route:KioiV2hpY2ggcHJvZmlsZSBkbyBJIGJvb3Q_Iioq -->
<!-- W3:OWNER fact=TOOLS-README key=route:KipBIGJvb3Qgd2FsbCoqIChwYXJrLCBTeXNFcnJvciwgaGFuZywgY3Jhc2gp -->
<!-- W3:OWNER fact=TOOLS-README key=route:KioiV2hhdCBkb2VzIGEgV09SS0lORyBib290IGRvIGF0IHRoaXMgc3RhZ2U_Iioq -->
<!-- W3:OWNER fact=TOOLS-README key=route:KioiSXMgdGhlIGd1ZXN0IGFjdHVhbGx5IFBBUktFRCwgb3Igd2FpdGluZyBmb3IgYSBjbGljaz8iKio -->
<!-- W3:OWNER fact=TOOLS-README key=route:KioiSG93IGZhc3QgaXMgdGhlIGd1ZXN0IGFjdHVhbGx5IHJ1bm5pbmc_IiAvICJkaWQgbXkgcmF0ZSBzdGltdWx1cyBsYW5kPyIqKg -->
<!-- W3:OWNER fact=TOOLS-README key=route:KioiV2FzIHRoZSBob3N0IGJ1c3kgZHVyaW5nIHRoaXMgcnVuPyIgLyAid2FzIHRoaXMgcnVuIHJlYWxseSBzb2xvPyIqKg -->
<!-- W3:OWNER fact=TOOLS-README key=route:KipBbiBpbnN0cnVtZW50IHByaW50ZWQgTk9USElORyBvbiBhIGRpYWdub3N0aWMgYm9vdCoq -->
<!-- W3:OWNER fact=TOOLS-README key=route:KipBIEpJVCBjb2RlZ2VuIGJ1ZyoqIChpbnRlcnDiiaBKSVQp -->
<!-- W3:OWNER fact=TOOLS-README key=route:KipOZWVkIHRvIGJvb3QgZm9yIGEgZGlhZ25vc3RpYyoq -->
<!-- W3:OWNER fact=TOOLS-README key=route:KioiV2hhdCBkb2VzIHRoaXMgcHJvZmlsZSBhY3R1YWxseSBzZXQ_Iioq -->
<!-- W3:OWNER fact=TOOLS-README key=route:KioiSXMgdGhpcyBhZGRyZXNzIDY4ayBvciBQUEM_IioqICh3aGljaCBwcm9iZT8p -->
<!-- W3:OWNER fact=TOOLS-README key=route:KioiRGlkIFggYWN0dWFsbHkgcnVuPyIqKiAoYWJzZW5jZSBjbGFpbSk -->
<!-- W3:OWNER fact=TOOLS-README key=route:KipBIGJvb3QgcGFya3MgYXQgYSBEaXNrIEZpcnN0IEFpZCBhbGVydCoq -->
