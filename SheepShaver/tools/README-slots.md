# Parallel-Boot Slot Protocol

Diagnostic boots use explicit profiles or prefs plus an atomic slot lease. Each run owns its prefs,
logs, NVRAM home, ports, and run directory. Writable media is a separate concern: use `sheep boot`
for its managed disposable copy, or use `--clone-ata`/a private image with the lower-level wrapper.
The slot number alone never makes a caller-supplied writable image safe to share.

## The rule

> **Never `pkill`/`killall` SheepShaver by name. Ever.**
> Every stop must target a PID recorded in the run's slot lease. Prefer the wrapper's timeout;
> for an early stop, verify that lease and send its exact `emu_pid` `SIGTERM`.
> Another agent — or the user — may be running an instance you can't see a reason for.

> **The reporting rule.** A boot outcome belongs to a PAIRING — ROM family x guest VM on/off x
> boot medium x guest System x launch path — never to one of those alone. Identify every arm from
> `rom_md5` in `<RUNDIR>/launch`, not from its label, and bound every negative by the timeout you
> actually waited. See [`../../docs/newworld-boot/BOOT-PAIRING-MATRIX.md`](../../docs/newworld-boot/BOOT-PAIRING-MATRIX.md).

> **All eight slots holding leases is NORMAL, and is not a reason to clear them.** A fresh agent
> arriving cold will find `/tmp/ss-slots/slot0..slot7` populated with leases from wrappers that have
> long since exited, plus stray files from other lanes. That is the expected steady state of a shared
> host, **not** a stuck system:
> - **`/tmp/ss-slots/` is GLOBAL across every agent and the user.** Identify YOUR runs by
>   `grep binary=` in `<RUNDIR>/launch` — **never by recency**, because another lane's newer run will
>   mislead you.
> - Plain **`ss-reap.sh`** is sanctioned: it is lease-aware and PID-verified, releases stale or
>   orphaned leases and spares healthy runs.
> - ⛔ **`ss-reap.sh --all` is FORBIDDEN.** It is an end-of-wave tool for a host you own exclusively,
>   and on a shared host it **kills other agents' live boots** — including ones you cannot see a
>   reason for. Several sessions have lost measurements this way.
> - ⛔ **Never reap or kill during an unleased e2e run.** `make e2e` (`run_newworld.py`, 9.2.2)
>   now runs through `ss-slot-boot.sh` and holds a normal slot lease, whereas `make e2e-oldworld`,
>   `make e2e-bench`, and `make e2e-workload` run isolated configs OUTSIDE the slot system and hold
>   **no lease** to protect them.
> - The wrapper acquires its own slot; you do not need a free-looking slot to start, and you should
>   not tidy one up to get one.

> ⚠ **THE [#1151](https://github.com/khawkins98/NewSheep/issues/1151) PERFORMANCE GATES ARE NOW NewWorld-DEFAULT-ON. Every [#1151](https://github.com/khawkins98/NewSheep/issues/1151) number in the corpus
> was measured with them OFF.** `NS_IJIT_CACHE`, `NS_MMIO_SPAN_FAST`, `NS_MMIO_SPAN_HULL` and
> `NS_GDM_SPAN_ONCE` graduated together (one dependency chain, one combined validation:
> [`../../docs/newworld-boot/I1151-GATES-COMBINED.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-GATES-COMBINED.md)).
> A NewWorld boot that names none of them now runs them ALL ON.
> - **Do not A/B a fresh run against a historical [#1151](https://github.com/khawkins98/NewSheep/issues/1151) number.** Anything recorded before this flip
>   is a DIFFERENT CONFIGURATION -- the guest retires roughly 3x the instructions in the same
>   wall-clock window, so every rate, count-per-second, per-dispatch and count-at-timeout figure
>   moves even when guest STATE is identical. To reproduce a historical measurement, add
>   `--env 'NS_IJIT_CACHE=0 NS_MMIO_SPAN_FAST=0 NS_MMIO_SPAN_HULL=0 NS_GDM_SPAN_ONCE=0'`.
> - **This is CPU, not progress.** The [#1151](https://github.com/khawkins98/NewSheep/issues/1151) park is unchanged: the same
>   `[NW-VM-SHADOW] INSTALLED ... hash=f459f486` line, `program_max=8`, no `[SYSV]`, no `[READY]`.
>   A timeout-terminated run does get slightly FURTHER before the SIGTERM (measured: `[ATA] read=830`
>   on-arm vs `829` off-arm at `--timeout 150`), so a count-at-timeout is not a state comparison.
> - **Read the state off the log, never off the launch line.** Each gate prints an unconditional
>   receipt at first evaluation -- `[IJIT] canonical translation cache armed=N (NS_IJIT_CACHE)`,
>   `[MMIO] span-at-a-time region lookup armed=N (NS_MMIO_SPAN_FAST)`, `[MMIO] span hull early-out
>   armed=N (NS_MMIO_SPAN_HULL)`, `[MMIO] guest-data-MMU single-query receipts armed=N
>   (NS_GDM_SPAN_ONCE)` -- and the boot's `CONFIG-FP resolved=...` carries all four. An ABSENT
>   receipt line means the gate was never evaluated, which is NOT the same as off.
> - Paravirtual (the 8.6 path, `make e2e-oldworld`) is untouched: `MachineFrontierGate` defaults these ON for
>   NewWorld only. Explicit env still wins in both profiles; `=0` still opts out.

## Quick start

```bash
SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --label my-experiment --timeout 45 \
    --env 'NS_PROBE_PC=0x50312250'
# stdout: SLOT=N RUNDIR=... EXIT=... TIMED_OUT=0|1 LOG=<rundir>/boot.log DIAG=<rundir>/jit_diag.log
```

> **A bare invocation (no `--profile`, no `--prefs`) is NOT independently bootable ([#839](https://github.com/khawkins98/NewSheep/issues/839)).**
> The built-in default prefs point at a NewWorld ROM, and loading it needs the
> `NS_M18_*` trampoline gates that only a profile supplies — without one the run dies in
> under a second with "Unsupported ROM type" in the log. Always pass `--profile <name>`
> (`newworld-native-product-v0228` with a 9.2.2 medium for the supported product arm;
> `heavy-baseline` and `heavy-finder` only for the advanced 9.2.1/v02.27 diagnostic rigs; `sheep
> profiles` lists them) or a `--prefs` template. A run that dies this way now exits 5
> instead of the old, misleading `EXIT=0`.

> **A profile alone does not supply a disk ([#1191](https://github.com/khawkins98/NewSheep/issues/1191)).** Almost every NewWorld/HEAVY profile
> enables the machine-layer ATA device (`NS_M18_DEV_ATA=1`) but ships **no default backing
> image** — that is deliberately left to the caller (`NS_M18_ATA_IMAGE=<path>`) or to `sheep
> boot`, which resolves a profile's `ATA_IMAGE=` asset name automatically. A **direct**
> `ss-slot-boot.sh --profile heavy-finder` call with neither reaches the ROM with the ATA
> device present and no medium behind it — a blinking question-mark floppy that looks like
> any other boot wall. `ss-slot-boot.sh` now refuses this combination outright (exit 2,
> instant) instead of booting to a dead state:
> ```
> ss-slot-boot: ERROR: no bootable disk configured for this launch ([#1191](https://github.com/khawkins98/NewSheep/issues/1191)).
>        NS_M18_DEV_ATA/NS_M18_DEV_ATAPI is enabled (profile=heavy-finder) but
>        neither NS_M18_ATA_IMAGE nor NS_M18_ATAPI_IMAGE is set, ...
> ```
> Fix: add `--env 'NS_M18_ATA_IMAGE=<path/to.dsk>'` (pair with `--clone-ata` for a private
> writable copy, e.g. against `/Users/Shared/macemu/q314-bootable-ata-locked-20260723.dsk`),
> `--env 'NS_M18_ATAPI_IMAGE=<path/to.iso>'` for CD/installer media, or launch through `sheep
> boot --profile <name>` instead of calling the wrapper directly.
>
> **Per-profile disk defaults** (see `SheepShaver/tools/boot-profiles/*.profile` for the
> authoritative ENV/PREFS lines — this table is a summary, not a substitute):
>
> | Profile (and everything that inherits it) | Disk by default? | Recipe |
> |---|---|---|
> | `heavy-baseline`, `heavy-frontier`, `light-contingency` | **No — and that's fine.** Neither `NS_M18_DEV_ATA` nor `NS_M18_DEV_ATAPI` is set; these measure a pre-disk NK/68k signature and never touch the boot device. | none needed |
> | `heavy-finder`, `heavy-finder-v0224`, `heavy-finder-v0227`, `heavy-ata-aim-addbus*`, `newworld-e2e*`, `newworld-product*`, `newworld-native-product`, `newworld-ati-*`, `newworld-vm-control`, `newworld-audio`, `vde-reconnect`, `instruction-fetch-default-regression` | **No.** All enable `NS_M18_DEV_ATA=1` (directly or via `INHERIT=heavy-ata-aim-addbus`/`newworld-product-base`) but supply no `NS_M18_ATA_IMAGE`. Refused by the guard unless you supply one. | `sheep boot --profile <name>` (resolves the profile's `ATA_IMAGE=` asset), or `--env 'NS_M18_ATA_IMAGE=<path>' --clone-ata` directly |
> | `newworld-native-atapi-921`, `newworld-native-atapi-922` | **No, deliberately** — `ATA_IMAGE=''` on purpose; the boot medium is a CD (`NS_M18_ATAPI_IMAGE`), not the ATA disk. | `--env 'NS_M18_ATAPI_IMAGE=<path/to.iso>'` |
> | `oracle-86-cfm-watch` (and any OldWorld/`macos86-hd.prefs`-style template) | **Yes** — the OldWorld prefs template has a `disk <path>` line copied into the run dir. | none needed |
> | `copland-*` | **Yes** — every Copland template has its own `disk <path>` line. | none needed |
> | Bare invocation, no `--profile`/`--prefs` | **No** — the built-in default prefs has `cdrom`/`bootdriver -62` only, no `disk` line, and sets no ATA gates (not independently bootable anyway, see [#839](https://github.com/khawkins98/NewSheep/issues/839) above). | pass `--profile <name>` |

**For HEAVY/NewWorld boots, use the named profile — do NOT hand-assemble the gate list:**

```bash
# Supported product arm (9.2.2, v02.28): name the profile AND the medium. `sheep boot --env ...`
# with no --profile is refused (#2939); it used to run the 9.2.1 heavy-finder rig and could say PASS.
SheepShaver/tools/sheep boot --profile newworld-native-product-v0228 --optical <iso-922 path>
# Advanced 9.2.1/v02.27 rigs: heavy-baseline = the pre-disk CONTROL; heavy-finder = the
# 9.2.1 HEAVY Finder rig. `sheep profiles` lists them -- never trust a name quoted in prose.
SheepShaver/tools/sheep boot --profile heavy-baseline          # preflighted (#355)
SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline --timeout 40   # direct
```

For hands-on NewWorld work, choose the surface explicitly. `newworld-play.prefs` mirrors the
SheepStation Console's product defaults (800x600, absolute input, hardware cursor); the separately
named `newworld-native-grabbed.prefs` is for relative-motion work in the native SDL window. Keeping
the latter is intentional, but calling it the general play configuration made manual testing cover
a pointer path users do not normally receive.

There are **three** display surfaces, and choosing the wrong one silently changes the arm:

| flag | VNC keys | other prefs | use it for |
|---|---|---|---|
| `--gui` | **stripped** (`vncserver`, `vncport`) | built-in runs also get `screen win/1024/768`, `displaycolordepth 32`, `hardcursor`, `nosound false`; a caller's template keeps its own | hands-on, interactive work. Also zeroes the default timeout and drops the profile's `EXPECT`/`ABSENT`/`REACHED` — an interactive session, not a measurement |
| `--gui-with-vnc` | **kept**, forced to `vncserver true` + per-slot `5900+SLOT` | **none** — no timeout, expectation or prefs delta against a plain run | watching a run you still intend to cite, and any `ss-visual-capture.py` run (pass its `--gui`, which relays this) |
| *(neither)* | kept if the template enables them; port rewritten to `5900+SLOT` | none | every ordinary diagnostic boot |

`NS_E2E_SOUND=1` (exactly) rewrites the run-local prefs to `nosound false`, after the VNC rewrites, and leaves every other template key alone. Templates default to silent; see [e2e README](../e2e/README.md).

`--test-boot` marks a test/harness launch ([#3741](https://github.com/khawkins98/NewSheep/issues/3741), maintainer decisions 2026-12-04). When the run-local prefs have no column-0 `noclipboard` line, `ss-slot-boot.sh` appends `noclipboard true` and records `test_boot=1` in the launch record, because the macOS pasteboard is shared with the person at the Mac and with every other lane ([#561](https://github.com/khawkins98/NewSheep/issues/561)). Every e2e runner passes it (`sse2e/harness_boot.py`), as do the agent launchers `ss-shortboot.py`, `ss-arena-audit.py`, `ss-poke-census.py`, `fleet-boot.py` and `ss-visual-capture.py`. A hands-on `sheep boot` or `make boot` does not pass it and keeps the emulator default, sharing **on**, like the app. For a diagnostic `sheep boot` you run by hand, add `-- --test-boot` to keep it off the host pasteboard. An explicit template line wins (`newworld-play.prefs` keeps `noclipboard false`), as does argv `--noclipboard false` after the prefs, which `make e2e-clipboard-922` uses on a private pasteboard. Launches whose effective `NS_SILICONSHEEP_CONSOLE` is `1` (SheepStation) are left alone. `test_slot_boot_dry_run.HostClipboardSharingDefaultsOff` pins this.

`--gui` is authoritative for built-in and caller-supplied prefs: the run-local copy drops only
`vncserver` and `vncport`, leaving the template's other choices intact. Plain runs (neither flag)
retain the template's VNC keys and receive the slot-specific port. `python3 SheepShaver/tools/test_slot_gui.py` pins all three
contracts.

**`--gui-with-vnc` is observed working ([#1849](https://github.com/khawkins98/NewSheep/issues/1849), 2026-09-29).** It removes the *prefs-level*
exclusivity, which is mechanical and tested offline. On `sheep boot --profile heavy-finder
--gui-with-vnc` (ROM 9.0.1 × 9.2.1 media, prefs `nogui=1 vncserver=1`), the emulator's window was
`onscreen=1 layer=0 alpha=1` in CGWindowList at 60, 90 and 120 s. At 90 s `vncdo capture` on the
slot port returned the Mac OS 9.2.1 Finder desktop (`[READY] desktop settled` at 35.1 s). The
`[WINDOW] intent`/`created` receipts matched. Evidence: `/Users/Shared/macemu/dumps/w1849-20260929-vnc4/`
(and `-r2`, `-vnc3` for `heavy-baseline`). One run; not a rate.

The `sheep boot` front door is load-bearing here: it preflights and makes the per-run writable copy
of `heavy-finder`'s ATA disk before forwarding the alternate prefs. Calling `ss-slot-boot.sh`
directly with either template attaches only its ROM and installer CD, not the Finder system disk.

> **Why the profile, not a hand-rolled `--env`?** Profiles pin reviewed gate names, admitted assets,
> and prefs. A typo can silently disable an experiment, a ROM is a prefs/asset choice rather than a
> free-form emulator flag, and a bare emulator can consume personal prefs. Use `--print-resolved` to
> inspect the actual launch and fix an `[S2B-ROM-MISMATCH]`; never bypass the identity guard. The
> canonical variable index is [`../docs/DIAGNOSTIC-INDEX.md`](../docs/DIAGNOSTIC-INDEX.md).

> **⚠️ `--env` is SPACE-separated, not `;`-separated.** Multiple vars go in one quoted,
> space-separated string. A `;`-joined string (`'A=1;B=1'`) silently sets only the first
> var → you unknowingly run the wrong gate config (e.g. forge instead of three-gate LLE).
> The wrapper now rejects `;`-joined tokens loudly, but write them right the first time:
> ```bash
> --env 'NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1'
> ```
> **Prefer `--profile <name>` over a hand-typed `--env` string for standard boots** —
> a committed profile in `SheepShaver/tools/boot-profiles/` is reviewed, reproducible,
> and bakes in the anti-`;` guard automatically. Use `--env` only for ad-hoc overlays
> on top of a profile (put `--profile` first so CLI flags win).
> A single value that itself contains `;` (e.g. `NS_M18_PAGED_READ=0xA:1;0xB:1`,
> `NS_PROBE_PC=0xA;0xB`) is fine as ONE space-token — the emulator parses the internal `;`.
> The wrapper echoes `caller env: …` at launch; the boot.log's `[S2B-FORGE-BYPASS] …
> NK_SUPERVISOR gate=N` line confirms the gate actually took. **Always confirm `gate=1`
> before trusting a "three-gate" measurement.**
> **`sheep boot --env` is the opposite: ONE `K=V` per flag, never split** — `sheep` and
> `ss-slot-boot.sh --setenv` refuse (exit 2) a value containing ` NAME=`; pass one flag per variable ([#1938](https://github.com/khawkins98/NewSheep/issues/1938)).

The wrapper acquires one of eight slots, renders run-local prefs/NVRAM/log paths, applies the
resolved profile and CLI overlays, and records exact process/media ownership in its lease.
`--unset VAR` removes a resolved default; an explicit CLI `--env` wins over profile values.
A key assigned more than once (a child profile flipping its parent's gate, or `--env`
overriding a profile) is recorded once, with the last assignment, which is the value env(1)
applies. `boot_sig`, `env_hash` and `instr_env_hash` already used that rule, so they are unchanged.
`--print-resolved` is the authoritative way to inspect defaults because profile internals change.
`--dry-run[=DIR]` goes one step further: it writes the **per-run launch record** — the same
`launch` file an archived boot carries, provenance fields and `boot_sig` included — plus its
rendered prefs, then exits without taking a slot and without starting an emulator. It is not a
lax mode: every config refusal still fires (binary, timeout, template, `--clone-ata` source, the
[#1191](https://github.com/khawkins98/NewSheep/issues/1191) no-bootable-disk guard), and what it skips is only what is meaningless with nothing
running — the host lease, slot acquisition, run pruning, the free-space floor, and the disk/ATA
copies a boot would read from. The record's first line is `dry_run=1` so it can never be misread
as the receipt of a boot. Contract tests: `SheepShaver/tools/test_slot_boot_dry_run.py`.
At timeout the wrapper targets its exact emulator with SIGTERM, records the exit, releases the
slot, and retains logs under `slotN/runs/<timestamp>.<pid>/`.

## Parallel outcome-only boots: `ns-boot-lock.sh`

Boot admission has two classes (policy: [HOW-WE-WORK "Boots"](../../docs/dev/HOW-WE-WORK.md#boots)).
Its shared-token and exclusive-lock claims require Python 3 and use `os.mkdir`: only
the process that creates the directory may publish an owner and run the command.
An existing directory waits; other creation errors, a missing/broken Python, or an
owner-publication failure refuse admission with exit 2. Only the creator registers
cleanup, so a publication failure removes its own claim before exiting.

Command-line `mkdir` success is insufficient on uutils coreutils 0.10.0: two concurrent
non-recursive calls can both return success for one directory ([#2356](https://github.com/khawkins98/NewSheep/issues/2356)). This repair
covers `ns-boot-lock.sh`; other clients, including `ss-slot-boot.sh`'s slot and host-lease
claims, were made strict separately in [#2370](https://github.com/khawkins98/NewSheep/issues/2370).
The reclaim grace periods and inherited-admission rules below remain in force; this
does not add generation identity or protect against external directory replacement.

```sh
# Outcome-only (clean=0): up to NS_BOOT_SHARED_MAX (default 3) at once. No --exclusive.
SheepShaver/tools/ns-boot-lock.sh shared --purpose "#NNNN smoke" -- \
    SheepShaver/tools/sheep boot --profile newworld-native-product-v0228 --optical <iso-922 path> \
        --timeout 180 --label my-run

# Timing, measurement (clean=1) or convergence: the host to yourself. Count-based work
# comparisons (blocks, bridged classes, instructions retired) stay on `shared`: see HOW-WE-WORK "Boots".
SheepShaver/tools/ns-boot-lock.sh exclusive --purpose "#NNNN timing pair" --measurement -- <launch>

SheepShaver/tools/ns-boot-lock.sh status     # who holds what
```

- **`shared`** takes a token under `/tmp/ns-boot-shared/tokenK`. It waits while `/tmp/ns-boot-lock` or
  the machine-wide lease `/tmp/ss-host-exclusive/lock` exists, and steps aside if either appears
  just as it wins a token.
- **`exclusive`** waits for the machine-wide lease, takes `/tmp/ns-boot-lock` with the usual owner
  file, then waits for every live shared token to drain. If the machine-wide lease appears during
  the drain (a `ss-slot-boot.sh --exclusive` boot), it releases `/tmp/ns-boot-lock` and queues again.
  Once it is past the drain, a later `ss-slot-boot.sh --exclusive` waits for it in turn.
- Admission passes through to a child only when the parent's is at least as strong:
  `NS_BOOT_ADMITTED` holds the parent's mode, and an `exclusive` request under a `shared` parent
  exits 2 rather than running beside other shared boots.
- Both wrap the command and release on any exit. Stale tokens follow the reclaim rules below: a live
  PID is never reclaimed, a dead PID after the 60 s re-check, and every reclaim is appended to
  `/tmp/ns-boot-lock.reclaims`. The post-grace re-check and the removal (and the `dead-since`
  record) run while holding a `flock` on the dead directory itself, so two waiters that judged the
  same dead token cannot both reclaim it. Before this, the second one's removal could delete the
  first one's new live token, and both boots ran (CI run 43671200460, cap 1, two payloads at once;
  the CLI/gate path had the window since [#2216](https://github.com/khawkins98/NewSheep/issues/2216)). A waiter that finds the lock busy re-checks on
  its next pass. No lock file is created, and a token path that is a symlink, fifo or plain file
  is never followed or reclaimed. A holder's exit removes its token only while the owner record
  still names it. Across accounts this fails closed: a dead token that this account cannot open
  (mode without read), or one that another account is reclaiming right now, is not reclaimed by
  this account, the same limit as another account's dead token in the sticky root.
- **Everything under the lock roots is untrusted input
  ([#3021](https://github.com/khawkins98/NewSheep/issues/3021)).** The roots are shared `/tmp`
  paths, so another account on the Mac can plant a symlink, fifo, hard link or directory there,
  or write any text into an owner file it creates. `ns-boot-lock.sh`, `ns-host-lease` and the
  slot wrapper therefore:
  - open every file under a root without following a symlink or blocking on a fifo, and append
    only to a regular single-link file (a planted path is refused, never followed);
  - create files with `O_EXCL` inside a directory opened by fd, and set modes with `fchmod`,
    never by path;
  - treat recorded text (owner files, purposes, `dead-since`, pids) as data: control
    characters become `?`, reads are bounded (4 KiB), a reclaim-log line is one line of at most
    1 KiB, and numbers are matched by strict patterns before any arithmetic.

  A shared root (`/tmp/ns-boot-shared`, the gate lock root) must be a real directory owned by
  this account or root, or another account's directory in the shared sticky shape (1777).
  Boot admission retains descriptors for the accepted roots through its wait and cleanup;
  later token mutations are relative to those descriptors. Root replacement refuses new
  admission. Configured ancestors must be owned by this account or root, with no group/other
  writes unless protected by a trusted owner's sticky bit; trusted system aliases such as
  macOS `/tmp` are resolved within that traversal. Unsupported ancestry is refused rather
  than relocating the host-wide pool. An unavailable/unsafe audit parent drops audit output.

  Recursive cleanup walks only its already-open token and child descriptors while holding the
  token's flock. It never traverses a replacement entry, and no external remover outlives the
  helper. An already-pending syscall can finish after helper death, and a final `rmdir` race
  can remove an empty replacement; neither grants recursive authority over that replacement.
  A foreign root owner can still deny service by filling, renaming or replacing its entries.
  These controls do not enforce the cap against a malicious account ignoring the protocol.
  Shared free claims validate the root, create the directory and publish the owner in one
  helper; final exact-claim validation still precedes the admitted receipt. Creation and Bash
  registration are not atomic: cancellation or a crash in that transfer can leave a closed,
  unpublished or dead-wrapper claim for normal recovery. A deliberately blocked foreground
  helper can defer the wrapper's signal trap until it returns. Unknown helper replies grant
  no cleanup authority; recovery never infers ownership from a PID or nonce alone.

  The slot root (`/tmp/ss-slots`) must be this account's directory under trusted ancestors,
  with group/other write bits already closed. An existing writable root is refused unchanged:
  closing its mode cannot validate children planted earlier. Set `NS_SLOTS_ROOT` to a new
  private directory under a trusted parent; do not recursively repair or delete existing live
  state. Secure existing roots and leases remain usable. A root-mode check does not authenticate
  the history of imported contents or state previously exposed by another tool.
- **The machine-wide lease is reclaimed under the same kind of lock
  ([#3022](https://github.com/khawkins98/NewSheep/issues/3022)).** Stale removal of
  `/tmp/ss-host-exclusive/lock` (`ns-boot-lock.sh`, `ss-slot-boot.sh`, `run_newworld.py`) and the
  golden-path gate's orphan release of the boot lock now go through `ns_lease_reclaim.py`. It
  re-judges the owner (a dead `owner_pid`; or an empty lock at least 5 s old; and no
  emulator running) and removes the lease while holding a `flock` on the lease directory itself.
  Two waiters can therefore no longer both remove one dead lease, the second one taking the next
  owner's live lease with it. A liveness probe that gets EPERM (another account's live process)
  now reads the owner as alive in every caller, and an unreadable, nonregular or invalid owner record is kept.
  Ownerless recovery uses an empty-directory removal so a late owner publication preserves
  the claim. Owner cleanup checks the lease's PID and token. Mixed checkouts still have the original
  race whenever an older non-locking remover participates.

- A hand-rolled strict directory claim for `/tmp/ns-boot-lock` does not drain shared boots.
- **SheepStation's boots wait at most 60 s, visibly ([#2979](https://github.com/khawkins98/NewSheep/issues/2979)).**
  The app passes `sheep boot --admission-wait 60`, which becomes `ns-host-lease shared --wait 60
  --refuse-rc 76 --status-lines`. `--status-lines` adds one machine-readable line per state change
  on stderr (`[BOOT-ADMISSION] state=waiting reason=shared-cap|exclusive|stale bound_s=N max=N`,
  `state=admitted waited_s=N`, `state=timeout reason=... waited_s=N bound_s=N`) beside the usual
  human lines, and a timeout exits 76. The app shows the reason and a Cancel button while waiting,
  and "did not start" when the wait runs out. Without the flag nothing changes: `sheep boot`, the
  slot wrapper, gates and e2e runners keep the `NS_HOST_WAIT` (7200 s) wait and their messages.
  Inside an existing admission (the golden journey) the boot passes straight through and prints
  `state=admitted waited_s=0 via=parent`. A shared token is held for a Mac's whole run, so a
  fourth app Mac waits for one of three to shut down, not just to finish starting. The roots are
  machine-wide: other accounts' boots count toward the cap, and a dead holder's token in
  `/tmp/ns-boot-shared` can be reclaimed only by its own account (the directory is sticky, 1777).
  With `--status-lines` the shared waiter takes a free slot before touching any dead token, so a
  crashed Mac's token costs nothing while another slot is free. Only when every slot is held does
  it try to reclaim a dead one. The grace that proves the holder dead counts from when that token
  was first seen dead, recorded as `dead-since` (an epoch and the owner file's checksum, written
  atomically) inside the token directory. A start that cannot finish the grace inside its bound
  waits out the bound and leaves the token; the next start (Retry) finishes the grace rather than
  restarting it. A changed owner ignores the record, a live pid is never reclaimed, and the record
  is removed with the token. A dead token this run failed to remove is not retried in the same run.
  The deadline is checked per token, so a timeout lands within the bound plus one poll step, and
  the reported reason is exclusive > stale > shared-cap. A `state=timeout` line is always
  preceded by a `state=waiting` line. Without `--status-lines` the CLI path is unchanged.

## Whole-host timing lease

**Functional boots and performance measurements have different admission.**
For a functional `run_newworld.py` journey, use `--slot-exclusive`: it forwards
the slot wrapper's `--exclusive` below, without the benchmark CPU-idle window.
Hold the separate mkdir boot lock before launching. Record load with canonical
`ns-loadgate.sh sample`, `monitor` and `report`; do not call `wait` or require
`QUIET` merely for functional correctness. High load alone does not refuse or
void that journey. Keep identity, private-media, bounded timeouts and all guest
acceptance checks. Label the evidence functional/load-recorded/timing-unqualified.
[HOW-WE-WORK](../../docs/dev/HOW-WE-WORK.md#boots) owns this distinction and the stricter
admission required for performance or explicitly load-sensitive claims.
`--slot-exclusive` is rejected with timing/observer qualification options;
functional repeat children inherit it, but each owns a separate slot lease.

`--host-exclusive`, in contrast, is the benchmark lease described here. Its
defaults require 20 continuous seconds with aggregate unrelated CPU <=100%
(one core, **not** 100% of the machine). These are performance-admission
defaults, not a universal development restriction. Do not select this mode
merely because a functional test needs exclusive ownership. The slot wrapper's
`--exclusive` alone does not impose that CPU ceiling.

A slot prevents file and port collisions; it does not make wall-clock performance
exclusive. Parallel emulators in other slots and sustained system work can still
bias a short boot A/B. For practical timing, let the lifecycle runner own one
machine-wide lease across the entire counterbalanced batch:

```bash
e2e/.venv/bin/python e2e/run_newworld.py --runs 3 \
    --ab-pref fastappletalk --ab-kind timing --host-exclusive
```

The runner creates `/tmp/ss-host-exclusive/lock`, waits for existing SheepShaver
and QEMU processes to drain, then requires a continuous quiet CPU window before
starting. Its token lets only the batch's descendants pass; other updated
`ss-slot-boot.sh` launchers queue before taking a slot. The runner samples unrelated
CPU load and foreign emulators throughout the batch and embeds that evidence in
`timing.json`; either a foreign emulator or five consecutive over-limit CPU samples
makes the result **INCONCLUSIVE**, never a timing claim. `--host-max-other-cpu` and
`--host-idle-seconds` tune admission, while `--host-exclusive-wait` bounds queuing.
CPU load is the change in each process's cumulative CPU time over the enclosing
wall interval, expressed as core percentage (100% is one fully occupied core).
It is not repeated `ps %cpu`, whose lifetime average does not describe concurrent
load during a short boot. Each evidence row records its actual sample interval.

This is deliberately cooperative. A launcher from an older checkout can ignore the
marker, so the monitor rejects the batch if one appears. Never kill such a run by
name; wait for it or move the benchmark to a dedicated host. The lease also records
macOS thermal state before and after the batch. It cannot reserve physical cores,
and it is not a substitute for a dedicated Apple Silicon performance runner.

Common variants:

```bash
# Named profile (canonical — self-documenting, reproducible, anti-semicolon guard built in):
ss-slot-boot.sh --profile heavy-baseline
# Ad-hoc overlay on top of a profile (--profile FIRST so CLI flags win):
ss-slot-boot.sh --profile heavy-baseline --env 'NS_PROBE_PC=0x50312250' --timeout 30
# See the fully resolved config (after INHERIT=) WITHOUT booting:
ss-slot-boot.sh --print-resolved --profile heavy-finder
# Write the per-run LAUNCH RECORD (+ its prefs and BOOT-SIG) with NO lease and NO emulator:
ss-slot-boot.sh --dry-run=/tmp/rec --binary /bin/echo --label x && cat /tmp/rec/launch

# Custom prefs template ('disk' lines are COPIED into the slot dir and rewritten;
# 'rom'/'cdrom' are read-only media and stay pointing at the shared originals):
ss-slot-boot.sh --prefs my-template.prefs --timeout 120 --label hd-boot
# (--config is a DEPRECATED alias for --prefs; still works, prints a note)

# Extra emulator CLI args after --:
ss-slot-boot.sh --profile heavy-baseline --label x -- --someflag

# Pin a slot / pick a binary:
ss-slot-boot.sh --profile heavy-baseline --slot 3 --binary /path/to/SheepShaver

# ONE var whose VALUE contains spaces -- NOT word-split. Use this for every asset path:
# the real ROM is '2001-12-19 - Mac OS ROM 9.0.1.rom', which --env would shred into 3 tokens.
ss-slot-boot.sh --profile heavy-finder --setenv "NS_M18_ATA_IMAGE=/Users/Shared/macemu/My Disk.dsk"

# Direct-launch isolation for a writable ATA image. The source is never modified;
# the run keeps an APFS/reflink clone beside its logs. This fails rather than making
# a full multi-GB copy when copy-on-write cloning is unavailable:
ss-slot-boot.sh --profile heavy-finder --clone-ata \
  --setenv "NS_M18_ATA_IMAGE=/Users/Shared/macemu/My Disk.dsk"

# Drop one of the wrapper's own env defaults (repeatable; the CLI form of a profile's UNSET=):
ss-slot-boot.sh --prefs oldworld.prefs --unset NS_ROM_LENIENT
```

**Exit status** (the script's own `# Exit status:` header comment is the source of truth; `--help` prints it):

| Code | Meaning |
|---|---|
| 0 | the emulator's own clean exit; a completed `NS_TERM_DUMP=1` watchdog drain also reports `EXIT=0 TIMED_OUT=1` after `[DUMP-DONE]` calls `_exit(0)`; or, with `--expect`/`--absent`, `BOOT-VERDICT: PASS` |
| 1 | the emulator's own nonzero exit. It is **not** the completed `NS_TERM_DUMP=1` drain receipt: `exit(1)` starts its atexit chain, whose final hook exits 0. |
| 3 | `BOOT-VERDICT: FAIL` — a required arming receipt was missing/unusable, or an `--expect` pattern was missing or an `--absent` pattern was hit |
| 4 | `BOOT-VERDICT: INCONCLUSIVE` — a `--reached` liveness control did not hold, so the run is not evidence either way (`docs/archive/2026-09-freeze/docs/TRUTH-PROTOCOL.md`, archived; [`docs/dev/HOW-WE-WORK.md`](../../docs/dev/HOW-WE-WORK.md) replaced it) |
| **5** | **the emulator reported EXIT=0 but never printed the `PowerPC CPU emulator` banner ([#839](https://github.com/khawkins98/NewSheep/issues/839))** — it failed *before* emulation started, e.g. `Unsupported ROM type`. Read `LOG=`; this is almost always a bare invocation that needed `--profile`. |
| 124 | the watchdog's SIGTERM killed it raw (no `NS_TERM_DUMP` handler) |
| 137 | SIGKILL escalation after the dump grace window. `[DUMP-DONE]` proves dump completion, not process exit; a child still alive at the deadline is killed and reaped. Raise `NS_SLOT_DUMP_GRACE` if dumps were truncated. |
| else | the emulator's own status |

A timed-out diagnostic boot may satisfy explicit `--expect`/`--absent` markers, but `TIMED_OUT=1` still records a watchdog-bound observation. A custody consumer must retain the raw terminal receipt and, for a controlled drain, require `EXIT=0`, one `[TERM-DUMP]`, and `[DUMP-DONE]` after it; neither status nor dump completion alone proves guest success.

### GUI test deadlines and late launches

An interactive app launch may request `timeout=0`; an automated GUI driver must
separately bound the actual guest lifetime under [HOW-WE-WORK](../../docs/dev/HOW-WE-WORK.md).
Timing out while acquiring a lease does not prove no child exists or will launch
later. Before releasing campaign custody, account for late publication and audit
owned processes, using the recorded PID/start identity, lease, run directory,
binary and private media. Apply the same exact-owner cleanup rules as any other
slot run; never kill by process name or reap foreign runs.

This is a driver obligation, not a statement that all app harnesses enforce it.
The [2026-11-16 sweep](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/PERF-EVIDENCE.md#local-validation-and-boot-work-2026-11-16)
found a late `timeout=0` guest after an UNMEASURED stage return. A returned test
status alone therefore cannot close the cleanup obligation.

### Ending at `[READY]`: `--stop-after-ready` (opt-in, default off)

A product boot reaches the Finder in under a minute and then idles until `--timeout`, holding
its slot and boot token. `--stop-after-ready` ends the run at `[READY] desktop settled` instead.
Name the profile: an ordinary `sheep boot --system` (no `--profile`) forwards only `--slot`,
`--quiet` and `--dry-run` and refuses this flag.

```sh
SheepShaver/tools/ns-boot-lock.sh shared --purpose "#NNNN smoke" -- \
    SheepShaver/tools/sheep boot --system my-922.dsk --profile newworld-native-product-v0228 \
    --timeout 300 --stop-after-ready
# ... SLOT=N RUNDIR=... EXIT=0 TIMED_OUT=0 LOG=...
# SHUTDOWN=clean STOP_AFTER=[READY]
```

1. Wait for `[READY] desktop settled` in `boot.log`, then `--stop-settle` seconds (default 10).
2. If the latest `[APP]`/`[READY]` line is not `frontApp='Finder' ... modal=0`, send nothing:
   `SHUTDOWN=n/a STOP_REASON=front-not-finder-or-modal`.
3. Otherwise request one guest Shut Down the way the e2e lifecycle runners do: SIGUSR1 to this
   run's exact emulator PID. The emulator presses the ADB Power key and then Return on the
   dialog that appears (`e2e/sse2e/shutdown_wait.py` sends the request, waits, and writes
   `RUNDIR/shutdown-wait.json`).
4. Wait `--stop-shutdown-wait` seconds (default 60, fixed: no progress extension).
5. If the emulator is still running, use the watchdog path unchanged: exact-PID TERM, then KILL
   after the grace window, recorded as `TIMED_OUT=1`.

**Hazard.** The emulator's Shut Down path presses Return on whatever visible dialog has a
default button; it does not check that the dialog is Shut Down. The guard in step 2 and the
fixed `[READY]` marker (an arbitrary `--stop-after MARK` is refused) narrow that window, but the
lifecycle runners also quit a first-boot Setup Assistant and check `modal_alert`, and this
option does neither. **Never use it with installer media**, and use it only on a disk whose
first-boot dialogs you know: a private clone of an installed system.

`SHUTDOWN=` is printed on its own line and appended as `shutdown=` (plus `shutdown_reason=` for
`n/a`) to `RUNDIR/launch`, and as `shutdown=` to the lease. The value itself never changes
`EXIT`, `TIMED_OUT` or `BOOT-VERDICT`. Stopping early does change what `--expect`/`--absent`
read: the log is shorter, so an `--absent` pattern has less time to appear, and it gains the
shutdown and atexit lines.

| `SHUTDOWN=` | Meaning |
|---|---|
| `clean` | exited inside the bound and the log has the guest's `Shutdown complete.` receipt |
| `timeout` | ended by the watchdog path: still running at the stop bound, or `--timeout` fired during the wait |
| `unacknowledged` | exited inside the bound without that receipt (for example a crash) |
| `n/a` | no request was sent; `STOP_REASON=` is `marker-not-seen`, `exited-during-settle` or `front-not-finder-or-modal` |

Why it also saves reports: a guest Shut Down leaves through `OP_POWEROFF` -> main-thread
`Quit()` -> `exit(0)`, so the whole atexit chain runs whether or not `NS_TERM_DUMP` is set.
A watchdog SIGTERM to a profile without `NS_TERM_DUMP` (the product profiles) runs none of it.
Measured 2026-11-12 (`newworld-native-product-v0228` named explicitly, private APFS clones of one
installed 9.2.2 disk, `NS_JIT_COMPILE_CENSUS=1`, host heavily loaded; evidence in
`/Users/Shared/macemu/dumps/epicycle-v2-2886-20261107-f9dg2ajs/lead-20261112-stop-after-ready/`):

| Run | End | EXIT / TIMED_OUT | `SHUTDOWN=` | Exit reports (`[JIT-CENSUS] when=exit`, `[SATURATION]`, `[DUMP-REGISTRY]`) |
|---|---|---|---|---|
| `--timeout 150` | watchdog SIGTERM | 124 / 1 | - | none |
| `--timeout 120`, `NS_TERM_DUMP=1` | watchdog SIGTERM, drained | 0 / 1 | - | all, plus `[DUMP-DONE]` |
| `--stop-after-ready` | guest Shut Down after the request | 0 / 0 | `clean` | all (`tag=normal-exit`); `[DUMP-DONE]` is gated on `NS_TERM_DUMP` and so absent |
| `--stop-after-ready --stop-shutdown-wait 1` (x2) | bound expired before the guest logged the request, then the watchdog path | 124 / 1 and **138** / 1 | `timeout` | none |

One boot per row except the last: these show the paths work, not their rates or durations. The
fallback's 138 (signal 10, SIGBUS on macOS; no crash report, nothing in the log) is unexplained
and did not repeat; until it is, a fallback's EXIT may differ from a plain watchdog end even
though `TIMED_OUT=1` and `SHUTDOWN=timeout` hold.

Since [#2958](https://github.com/khawkins98/NewSheep/issues/2958), a run whose SIGTERM is not owned by the `NS_TERM_DUMP` or native-wire drain (product
profiles with `HARNESS_DIAGNOSTICS=0`, bare `sheep boot` on them, native NVRAM off) takes SIGTERM
on a dedicated thread and still dies by SIGTERM; its log starts with `[TERM-ROUTE] installed`, and
`NS_TERM_ROUTE=0` restores the old default action. The race is reproduced offline, not yet shown on
the emulator, so a 138 is still worth its crash report. That report tells the two causes apart:
this race reads `EXC_BAD_ACCESS (SIGBUS)` on the CPU thread with termination reason
`Terminated: 15`, while a genuine fault reads `Bus error: 10`.

On native-NVRAM lanes the native-wire drain owns SIGTERM instead: the first TERM asks the CPU to
unwind (`[HOST-QUIT] force request published`), `Quit()` runs its normal teardown and the run exits
143. Since [#2985](https://github.com/khawkins98/NewSheep/issues/2985) the drain keeps waiting, and each further TERM is one more unwind request with its
own `[HOST-QUIT] SIGTERM <n> on the native-wire thread` line; it never kills the process directly.
A further TERM ends one nested guest routine that never returns (the [#2975](https://github.com/khawkins98/NewSheep/issues/2975) rule), so a run stuck
that way no longer needs the wrapper's KILL. A TERM that lands while the emulator is already tearing
down is harmless.

Since [#2974](https://github.com/khawkins98/NewSheep/issues/2974) the wrapper reads that signature itself, from the report's structured fields rather
than its display text. For each retained report it prints one
`ss-slot-boot: crash_class=term-race|fault|unknown route=installed|absent|unknown` line (with
`term_signal=<n> (<name>)` for the first two) and records `crash_class=`, `crash_route=` and
`crash_term_signal=` in `launch`. `term-race` is an `EXC_BAD_ACCESS` with `SIGBUS` or `SIGSEGV`
whose termination is a SIGNAL code other than the fault's own (10 or 11); `fault` is the same
exception ended by its own signal; anything the report cannot settle (no exception or termination,
`EXC_CRASH`, SIGABRT, an unparseable copy) is `unknown`, never `fault`. `route` comes from this
run's `[TERM-ROUTE] installed` receipt; a term-race for a signal that receipt lists prints a
`REFUTES` warning and `crash_route_refuted=1`, while one from an unrouted signal says the route did
not cover it. In the [#2974](https://github.com/khawkins98/NewSheep/issues/2974) model a default-action SIGTERM, SIGALRM or SIGUSR1 aimed at the
faulting thread raced into SIGBUS, while SIGINT, SIGQUIT and SIGHUP did not (0 in 40-300 trials
per arm), so SIGINT and SIGQUIT are deliberately not routed; SIGUSR1 has a handler in the emulator
and nothing sends SIGALRM. Model only, kernel reason not traced, emulator unmeasured; table in
`ns_term_route.h`.

**Residual race window.** The step 2 check reads the latest logged `[APP]`/`[READY]` line, which
is a logged snapshot, not the live screen. A dialog that appears after that line is written, or
between the check and the Return press in the emulator's Shut Down path (steps 3 and 4), is not
seen, and Return would confirm its default button. The guards narrow the window; they do not
close it. This is one more reason to use only a disk whose first-boot dialogs you know.

**What the offline tests cover.** `SheepShaver/tools/test_slot_stop_after.py` runs a fake
emulator, no guest. Its positive control is the honouring child (`SHUTDOWN=clean`, request seen
in the log); the ignoring, no-receipt and early-exit children cover the other outcomes. The
modal test checks that no request is sent when `modal=1` is already logged before the check
(SIGUSR1 would kill that child, so a clean exit proves nothing was sent). It does not cover a
dialog that appears after the check, and it does not show that a real guest's dialog is
confirmed; boots measure that.

**Validated arm, and only this arm:** `newworld-native-product-v0228` (Coherent default, VM
declined by the hybrid policy, that profile's default before [#3451](https://github.com/khawkins98/NewSheep/issues/3451); pin `NS_M18_GUEST_VM_OFF=1`
to reproduce it) on a private clone of an installed 9.2.2 disk with no first-boot Setup
Assistant. Not measured anywhere else, including that profile's current guest-controlled
default: the install-shutdown stall is a known defect, and how the option behaves with a Setup
Assistant or any other dialog in front is not measured. No profile opts in.

### One arm at a time: `--exclusive`

For an ordinary diagnostic arm that must not share the machine (a load- or
timing-sensitive stall such as [#1608](https://github.com/khawkins98/NewSheep/issues/1608)), pass `--exclusive` to `ss-slot-boot.sh`
(through `sheep boot ... -- --exclusive`, or `ss-visual-capture.py --boot-arg=--exclusive`).
The wrapper takes the same `/tmp/ss-host-exclusive/lock`, writes its own PID and a
token, waits for running SheepShaver/QEMU processes to exit, launches, and releases
the lock when the run ends, including on timeout, refusal or interrupt. Other
updated launchers queue behind it. A lock whose owner PID is dead is reclaimed only
when no emulator remains, and release removes only the lock generation carrying
this wrapper's token. `ns-boot-lock.sh` applies the same reclaim rule while it waits
on this lease (logged as `state=HOSTX-DEAD-OWNER` in `/tmp/ns-boot-lock.reclaims`).
Before [#2307](https://github.com/khawkins98/NewSheep/issues/2307) it only waited, so a leaked lease stalled every admitted boot. `host_exclusive=acquired|inherited|off|dry-run-not-acquired`
lands in `launch` and the lease. `NS_HOST_EXCLUSIVE_WAIT_SECONDS` (default `NS_HOST_WAIT`, 7200 s)
bounds acquisition and drain together.

The wrapper recognises an emulator by its executable name (`pgrep -x`), not by
command-line text. The names are `SheepShaver` and the pattern `qemu-system-ppc.*`.
Before this fix, the QEMU check also matched any process whose arguments mentioned
qemu-system-ppc, such as a queued lock waiter's script. Two exclusive waiters could then
block each other until one timed out.

For `ss-visual-capture.py`, host admission happens **before** the wrapper publishes
the lease that proves which run belongs to the capture. Its `--pin-timeout` defaults
to 7260 seconds, just beyond the wrapper's ordinary 7200-second exclusive wait;
set it above a custom `NS_HOST_EXCLUSIVE_WAIT_SECONDS` when necessary. It is
independent of `--timeout`, which bounds the guest boot after admission. If no
owned lease appears before the pin deadline, the capture refuses with exit 4 and
does not attribute a same-label run or retain its logs. A successful pin starts a
fresh 30-second VNC-port readiness window. Initial pinning requires the lease's
numeric `emu_pid` to name a live descendant of its owned wrapper; a missing PID
waits for publication, while a published malformed, dead or unrelated PID refuses.
The manifest retains the emulator PID with wrapper/start/label/rundir identity.
After authentication, emulator exit stops further frames while retaining that
run's own artifacts, including when wrapper cleanup has not yet published its exit.
`--schedule` times (including t8 or t480) start when that pinned run's VNC port is ready, so time spent queued does
not consume the frame schedule. The manifest records `pin_elapsed_s` and
`schedule_origin_launch_s`; each frame's `elapsed_s` remains launch-relative,
while `capture_elapsed_s` is relative to VNC readiness.

It serialises cooperating launches; it does **not** sample CPU load, so it is not
timing evidence on its own.

### Directory claims in the slot wrapper ([#2370](https://github.com/khawkins98/NewSheep/issues/2370))

`ss-slot-boot.sh` requires `python3` when it takes a slot or creates its own
machine-wide lease. Each claim uses `os.mkdir`: only the syscall's creator may
publish an owner. EEXIST is contention; missing or failing Python and other
filesystem errors refuse the launch without falling back to external `mkdir`.
Dry-run and config-only queries do not take these claims. Parent-directory setup
still uses `mkdir -p`.

This changes the three acquisition points, including reacquisition after stale
slot removal. The existing stale-owner, publication-grace and generation-aware
release limits still apply. Owner-file publication failure and broader reclaim
or release races are not repaired by this change; a creator can still leave an
anonymous claim if publication fails. No guest, media-lifecycle, timing or
host-wide exclusion acceptance was measured by its private-root unit tests.

### Unit tests must isolate BOTH shared resources ([#1675](https://github.com/khawkins98/NewSheep/issues/1675))

A no-guest unit test that runs `ss-slot-boot.sh` against a fake emulator arbitrates
nothing on this machine, so it must never join the queue for it. Setting only
`NS_SLOTS_ROOT` is the trap: the per-slot lock moves into the fixture, but the
wrapper still waits on the real `/tmp/ss-host-exclusive/lock`, so another agent's
`--exclusive` boot stalls the test for up to `NS_HOST_EXCLUSIVE_WAIT_SECONDS`
(1800s by default). Six cases did exactly that, and the observer tier scored the
stall as a code failure -- one of them as a bare `0 != 1`, indistinguishable after
the fact from a regression.

Set **both** roots into the fixture, plus an empty `NS_HOST_EXCLUSIVE_TOKEN` so an
inherited parent token cannot pull the test back onto the host lease:

```python
env = {**os.environ,
       "NS_SLOTS_ROOT": str(tmp / "slots"),
       "NS_HOST_EXCLUSIVE_ROOT": str(tmp / "host-exclusive"),
       "NS_HOST_EXCLUSIVE_TOKEN": ""}
```

`make test-tools-ci` also sets both on its recipe line, so a module that forgets is
covered there; a module run by hand is not.
`test_gates_task_portable.ObserverToolsHostLeaseWitness` is the in-band detector for
both, and is mutation-checked against removal of either module's isolation.

Keep those two variables **on the recipe line**. As `test-tools-ci: export VAR = ...`
lines above the target they break `test_env_catalogue_parity`, which reads the first
line matching `^test-tools-ci:` and would then parse an empty recipe.

If a tool unit can still be blocked, `gates.sh` publishes an `OBSERVER-HOST-LEASE`
witness and appends a CAUTION naming the lease owner to the step's detail. It does
**not** change the verdict. A step-global witness cannot say which case was blocked,
so it must not adjudicate one: an earlier draft downgraded the step to UNMEASURED and
promptly excused two unrelated real failures on its first live gate run.

Current practice is to hold `/tmp/ns-boot-lock` **and** pass `--exclusive`. Take the
lock with an atomic `mkdir /tmp/ns-boot-lock`, write an owner file inside it, and remove
it on exit. A hand-rolled lock is read by no launcher, so it never replaces this flag. A lock
taken by `ns-boot-lock.sh exclusive` is different: its owner file says `mode=exclusive`, and
`--exclusive` waits while its owner is alive and is not this boot's own parent (or the boot was
admitted with `NS_BOOT_ADMITTED=exclusive`). It waits before taking the lease and backs off if
the lock appears just after, so it never holds the lease while waiting. `run_newworld.py
--host-exclusive` takes the lease in its batch parent, so its slot wrappers inherit it and skip
this check; its `HostExclusiveLease` applies the same rule itself. Under
`NS_BOOT_ADMITTED=shared`, `--exclusive` exits 2 at once rather than wait on a run that is
draining its own token. Agents still
use it to serialise with each other, including work such as `make e2e-oldworld` or
`make e2e-bench` that does not pass through the wrapper. The mkdir lock has no queue. An agent that releases it and
then re-acquires it can be overtaken by another waiter, so re-check the owner file
before assuming the order. The owner file's contents and the rule for a lock whose
owner has died are specified below.

### The `/tmp/ns-boot-lock` owner file, and when a lock is dead ([#1608](https://github.com/khawkins98/NewSheep/issues/1608) follow-up)

Write `/tmp/ns-boot-lock/owner` immediately after the `mkdir` succeeds, and remove the
directory from an `EXIT` trap. The file is `key=value`, one per line. **Three keys are
mandatory:**

| key | required | what it must contain |
| --- | --- | --- |
| `pid=` | **yes** | The PID of a process that stays alive for the whole hold — your shell, your wrapper, your runner. Not a PID that exits between steps. |
| `started=` | **yes** | When the lock was taken, `date -Iseconds` (local time with offset). |
| `purpose=` | **yes** | One line: what is being run, and its bound. Enough for a waiter to recognise a legitimate long hold. |
| `expires=` | no, but write it for any hold over the 6-minute cap | The latest time this hold is expected to end. Advisory only — see below. |
| `measurement=1` | only for a **`clean=1`** run or a matrix containing one | Exactly this line. Asks builds and gates to wait while you hold the lock; see [below](#measurement-leases-hold-builds-and-gates-1938-host-hygiene). Omit it for functional boots and pre-registered outcome-only `clean=0` matrices. |
| `agent=`, `host=`, `rundir=` | no | Whatever helps a human find you. |

```
pid=54321
started=2026-09-19T14:02:11+01:00
purpose=#1704 stvx write repro, ss-slot-boot --profile heavy-finder-v0227-vmon --timeout 330
expires=2026-09-19T14:09:30+01:00
rundir=/Users/Shared/macemu/dumps/i1704-20260919/T1
```

**Why `pid=` is mandatory.** Without it a waiter cannot tell a sanctioned 900 s
convergence run from a crashed agent that never ran its `EXIT` trap, and must assume the
worst — i.e. wait. Measured 2026-09-19: an owner file of a single line with no PID, no
timestamp and no purpose blocked a waiting agent for **42 minutes** against a documented
6-minute cap, and the waiter correctly refused to steal it. Writing `pid=` is what
protects *your* long run from being reclaimed.

**Classifying a lock you are waiting on.** Read the owner file, then:

- **LIVE** — `pid=` parses and `kill -0 <pid>` succeeds. ⛔ **Never reclaim a live lock,
  no matter how long it has been held, and never for being past its `expires=` or past
  the 6-minute cap.** A live over-run is a conversation with its owner, not a reclaim.
  Wait, or escalate to the maintainer.
- **DEAD** — `pid=` parses and `kill -0 <pid>` fails (no such process). Reclaimable, with
  the grace step below.
- **UNATTRIBUTED** — no parseable `pid=`, or no `owner` file at all. There is nothing to
  probe, so it is reclaimable only once the lock directory's own mtime is more than
  **16 minutes** old (the 900 s convergence cap plus a minute of grace). Until then treat
  it as LIVE.

**Reclaiming a dead lock.** Any agent waiting for the lock may reclaim it. Reclaiming
means *removing the directory*, and nothing else:

1. Wait **60 s**, then re-read. If the `owner` file changed, or a `pid=` now answers
   `kill -0`, it was not dead — go back to waiting. (This is the PID-reuse and
   slow-writer guard.)
2. Copy the dead owner file's contents somewhere you can quote.
3. `rmdir`/`rm -rf /tmp/ns-boot-lock`, then take it yourself with the usual atomic
   `mkdir` — if that `mkdir` loses to another waiter, you lost the race; wait normally.
4. **Record it.** Append one line to `/tmp/ns-boot-lock.reclaims` (it survives the
   directory), and carry the same facts in your own new owner file:

   ```
   reclaimed_from_pid=54321
   reclaimed_started=2026-09-19T14:02:11+01:00
   reclaimed_at=2026-09-19T14:51:38+01:00
   ```

5. **Say so in any claim that rests on the boot you then ran.** A reclaimed lock means a
   previous boot ended abnormally, so the host may hold strays, half-written artefacts, or
   a dirty image — the run after a reclaim is not a clean-host run until you have shown it
   is.

⛔ **Reclaiming is not killing.** It removes a directory; it signals no process. **Never
kill a process you did not start**, and never by name — a surviving SheepShaver belonging
to the dead owner is a separate problem, handled by exact PID through
[`ss-reap.sh`](#the-reaper-ss-reapsh) by whoever owns it, and never with `--all`.

### Measurement leases hold builds and gates ([#1938](https://github.com/khawkins98/NewSheep/issues/1938) host hygiene)

The boot lock serialises boots. It does not serialise compiles. Gate runs have their own host-wide
queue, `/tmp/ns-gates-lock` ([#2072](https://github.com/khawkins98/NewSheep/issues/2072); shared and exclusive classes, see
[below](#host-gate-lock-classes-2026-11-07)), which orders gate runs against one another but does
not hold them off a measurement; the lease below does that. The gate lock is described in
[CONTRIBUTING](../../CONTRIBUTING.md#build-and-gate-selection). On 2026-09-24 ([#1938](https://github.com/khawkins98/NewSheep/issues/1938) arm-1
RESULT comment, VERIFIED) another agent's builds and gates ran during a pre-registered
measurement matrix and pushed its "quiet" cells to load5 11-17.5. load5 cannot show this inside a
loaded cell, because there the stressor is itself the load.

**The marker.** A runner with a `clean=1` cell adds the line `measurement=1` to a `key=value` file that also
has a numeric `pid=` for a process alive for the whole hold (plus `started=` and `purpose=`, as
above). Two files are read:

| file | scope | who writes it |
| --- | --- | --- |
| `/tmp/ns-boot-lock/owner` (`NS_BOOT_LOCK_ROOT`) | one arm | `ns-load-ab`, when its matrix contains a clean cell |
| `/tmp/ns-measurement-lease` (`NS_MEASUREMENT_LEASE`) | a whole matrix, **including the gaps between arms** when the boot lock is released | `ns-load-ab`, when its matrix contains a clean cell (`--measurement-lease`) |

A marker counts only while its `pid=` is alive. If the pid is dead or missing, the marker is
reported as `IGNORED` and does not hold anything, so a crashed runner cannot stall every build on
the host. A boot hold without `measurement=1` never holds a build. This applies to functional
boots and pre-registered outcome-only matrices
([HOW-WE-WORK](../../docs/dev/HOW-WE-WORK.md#boots)). Other runners with a clean cell should write the same key.
Today only `ns-load-ab` does.

**Who waits.** [`ns-measurement-lease.sh`](ns-measurement-lease.sh) `check` exits 0 when clear
and 3 when a measurement is held. `wait` polls every `NS_MEASUREMENT_POLL` s (default 15) for up
to `NS_MEASUREMENT_WAIT` s (default 3600) and exits 3 if the lease is still held at that bound.
It is called by:

- `tools/gates.sh`, before **every** gate of every tier except `docs`. A gate that is still held
  at the bound is reported as `GATE <name>: UNMEASURED (scored measurement lease held ...; gate
  NOT RUN ...)`. It is not reported as FAIL.
- `make build-ss` and `make test-jit` (the `measurement-lease-wait` prerequisite, listed first).
- **Any `make` in `SheepShaver/src/Unix`** ([#2064](https://github.com/khawkins98/NewSheep/issues/2064)): `make -C SheepShaver/src/Unix`,
  `cd src/Unix && make -j8`, `taskpolicy -b make ...`, and every SheepShaver target that recurses
  into it. `Makefile.in` includes [`ns-measurement-lease.mk`](../src/Unix/ns-measurement-lease.mk),
  which waits at parse time, so under `-j` no object starts compiling before the wait ends. It
  prints nothing on a clear host (`wait --quiet`). Still held at the bound, the build stops with
  `measurement lease: not building (helper exit 3 ...)` and compiles nothing. It skips `-n`,
  `clean`/`distclean`/`depend`/`dep`/`uninstall`, and sub-makes below one that already waited
  (`NS_MEASUREMENT_LEASE_WAITED`).
- `src/Unix/autogen.sh` ([#2064](https://github.com/khawkins98/NewSheep/issues/2064)), before it runs any generator or `configure`.
- SheepStation's `pnpm dev`, `build`, `test`, `typecheck`, `vite:dev`, and `vite:build`,
  plus the direct
  `test/webview/build-ui-test.sh` and `test/private-storage.sh` build/test scripts ([#2340](https://github.com/khawkins98/NewSheep/issues/2340)).
  [`measurement-command.sh`](../../SheepStation/tools/measurement-command.sh) waits before
  starting Tauri, Cargo or the frontend compiler, preserving arguments, environment and exit
  status. `build:ui-test`, `build:ui-test:app`, `test:private-storage`, `check` and the default
  `test:webview` build reach these same entrypoints. GUI-only drivers and `test:webview --no-build`
  do not compile. `product-smoke` already waits through `tools/gates.sh`; no extra gate hold is
  added. The private-lease fixture runs with `pnpm test:measurement-lease` (also in `pnpm check`),
  without starting a real compiler, guest or host-wide measurement.

**Not held:** `./configure` typed by hand, `make -C SheepShaver/src/machine`, tool unit-test
compiles, arbitrary hand-typed `cargo`/`pnpm exec tauri` commands,
`SheepShaver/Makefile` targets that do not reach `build-ss`, and any older checkout. For
those, run `bash SheepShaver/tools/ns-measurement-lease.sh wait --who "<what>"` first. The hold is
checked once, when the build starts. A measurement that starts during a long build is not
protected from the rest of it; this once-at-start admission cannot halt an already-running
compiler or the later rebuilds of an admitted long-lived `pnpm dev` session.

**Override:** `NS_GATES_IGNORE_MEASUREMENT=1` proceeds anyway, with a banner on stderr naming
the held lease. Anything built under the override may contaminate that measurement. When a lease
**is** held, the helper also writes a **receipt**. It prints one line on stderr and appends the same
line to `/tmp/ns-measurement-lease.receipts` (`NS_MEASUREMENT_RECEIPTS`):

```
[MEASUREMENT-LEASE] RECEIPT ts=<epoch> who=make all in <dir> (make pid N) caller_pid=<pid> user=<login> cwd=<dir> lease=[MEASUREMENT-LEASE] HELD source=... purpose=...
```

A lease owner attributes a `VOID-CONTAMINATED` arm by matching `ts=` against the arm's window.
No receipt is written when no lease is held. `ns-load-ab` does not read the file yet: the census
voids the arm on its own, and the receipt says whose build it was. Tell the owner anyway.

**Which checks need clean cells.** The hold protects a check only when a compile could change its
score:

| check | cell | registration |
| --- | --- | --- |
| timing-scored: ticks-at-READY bands, load/latency A/Bs, any PASS/FAIL against a timing band | **clean** | quiet cells are clean by default in `ns-load-ab`. Set `clean=1` on a loaded cell whose score is still timing |
| outcome-only: reached `[READY]`/Finder, `$AF0` bomb or no bomb, `SAME-OUTCOME`/`DIFFERENT-OUTCOME` without a timing band | `clean=0` allowed | declare `clean=0` on the condition **in the pre-registration**. A foreign compile is then recorded in `REPORT.txt` but does not void the arm |

`ns-load-ab` names the matrix mode `clean-cell-protected` if any condition is `clean=1`, and
`outcome-only` if all conditions are `clean=0`. The mode appears in its plan and report so a
reader can tell whether builds were held. The `clean=0` declaration needs an outcome at a
fixed guest point when wall-time censoring could otherwise change the result.

Decide `clean=` before the first arm and write it in the pre-registration. Changing it after
seeing a census hit is forging. If **all** cells are `clean=0`, `ns-load-ab` omits both
`measurement=1` markers; builds may run, and the compiler census and load record describe that
interference. Score only the declared guest outcome at an admitted guest point. A wall timeout
remains censored, and elapsed time, progress by a wall deadline, timing bands, or an attribution
that depends on a stable host are not qualified by such a matrix. If **any** cell is `clean=1`,
the runner holds the build lease across the whole matrix, including gaps and `clean=0` arms,
because a build started between arms could continue into a later clean cell.

**The witness when cooperation fails.** `ns-load-ab`'s compiler census
([README](README.md#host-load-ab-harness--ns-load-ab-1938-acceptance-1608-stimulus)) samples for
foreign compiler, linker and test-runner processes before, during and after each arm, and marks a
contaminated clean-cell arm `VOID-CONTAMINATED`. The hold is only cooperative. A build from an
older checkout, or any build that bypasses the hooks above, is caught only by the census, and only
if a sample lands while that build is running. An overridden build also leaves a receipt (above).

**Opt-in background QoS for gates.** `NS_GATES_QOS=utility|background tools/gates.sh <tier>`
re-executes the runner under `taskpolicy -c <class>` (macOS), so every build and test step
inherits the clamp. Any other value, or a host without `taskpolicy`, is refused (exit 2); the
runner never silently continues without the clamp. The clamp lowers a gate's interference but
does not make it safe to run during a measurement. Only the lease hold does that. The clamp is
not the default because it slows the gate. Measured cost, **n=1 each, same checkout, no ccache
(`CCACHE_DISABLE=1`), from `make clean`, host not quiet**:

| step | default | `utility` | ratio |
| --- | --- | --- | --- |
| `make build-ss` full rebuild | 11 s | 23 s | 2.1x |
| `NS_HARNESS_BATCH=1 make test-jit` | 86 s (`score=100`) | 257 s (`score=100`) | 3.0x |

These timings were measured on 2026-09-24 on the 4P+6E maintainer host. The default arm ran
first, and each rebuild ran 153 compile commands. load5 was 3.3-3.7 during the default arm and
the `utility` build. It rose to **9.92** during the `utility` `test-jit`, so that 3.0x includes
contention from other work on the host. Giving way to that work is the purpose of the clamp, but
it means the ratio does not measure the clamp alone. `background` was not timed. It should be
slower than `utility`, because it also throttles I/O and confines work to the efficiency cores.

### Host gate lock classes (2026-11-07)

The gate lock (`/tmp/ns-gates-lock`, [CONTRIBUTING](../../CONTRIBUTING.md#host-gate-lock))
has two classes on one `flock` file:

| Class | Tiers | Concurrency |
| --- | --- | --- |
| shared | `tools`, `observer*`, `inner`, `task`, `task-observer` (build, unit tests, lint) | up to `NS_GATES_SHARED_MAX` runs (default **2**), via `LOCK_SH` plus one of N slot flocks in `shared/` |
| exclusive | `golden`, `product-smoke`, `nvram`, `full`, `full-observer`, and any unclassified tier (boot or GUI) | alone (`LOCK_EX`); waits for every shared holder |

Both classes share one arrival-order queue ([#2179](https://github.com/khawkins98/NewSheep/issues/2179)), so a waiting exclusive run is never overtaken
by later shared arrivals. A `gates.sh` from before the shared class takes `LOCK_EX` on the same file
and the same queue, so mixed versions stay correct. `NS_GATES_LOCK_MODE=exclusive` takes a shared
tier alone, for example to time a step. Every holder publishes `holders/<pid>`, and `owner` names
the most recent holder for older readers. `history.log` lines carry `mode=`, and each gate adds an
`event=gate ... name= status= secs=` line.

**Why the cap is 2 (measured, 2026-11-07, n=1 per cell).** Holding the gate lock (so no other gate ran), N copies of a
task-tier core, `NS_HARNESS_BATCH=1 make test-jit` then the machine suite, ran at once in N
separate configured worktrees of `origin/main` d76fd296c. Background load1 from other agents'
boots was 5-10 throughout.

| N at once | test-jit (s) | machine suite (s) | per copy | throughput vs back-to-back |
| --- | --- | --- | --- | --- |
| 1 (two samples) | 155, 131 | 60, 53 | ~200 s | 1.0x |
| 2 | 176, 176 | 77, 76 | 253 s (1.27x) | 1.6x |
| 3 | 202, 202, 202 | 75, 75, 76 | 277 s (1.39x) | 2.2x |

That is nowhere near the 2026-09-26 regime (machine suite 1100-2850 s), which came from three to
five whole runs **plus** boot matrices. A replay of the measured arrivals in `history.log`
(2026-11-05..07, 59.7 h, 147 runs) reproduces the observed queue wait at cap 1 (44.4 h against
44.5 h) and predicts **22.1 h at cap 2 and 19.2 h at cap 3** (16.3 h at cap 2 with the tool-unit
fan-out below), with golden-path waits also falling
(12.3 h to 8.2 h at cap 2), because shared runs drain the line faster. Cap 3 buys about 2 h more
and was not chosen as the default. That leaves headroom for boots and builds, which never take
this lock. `NS_GATES_SHARED_MAX=3` is measured-safe for the steps above.

**What a shared run does not guarantee.** It does not guarantee a quiet host: up to cap-1 other gate
runs may overlap it, and boots never took this lock. A step that scores wall time must not be read
as a timing measurement from a shared run. The machine suite's cost budgets already report
`ADVISORY UNMEASURED` on a loaded host rather than failing ([#2025](https://github.com/khawkins98/NewSheep/issues/2025)). For a timing claim, use a
measurement lease or `NS_GATES_LOCK_MODE=exclusive`.

**Tool-unit fan-out.** The local `observer tool units` gate runs `test-tools-ci`'s module list one
process per module, `NS_GATES_TOOL_JOBS` at a time (default 4), through
`tools/unittest_fanout.py` (`TOOL_UNITTEST_RUNNER` in `SheepShaver/Makefile`). Measured on the same hold: the full module list took
**470 s at `-j 4`** (load1 21) and 427 s at `-j 8` (load1 70), against a serial median of
1,087 s (n=33 receipts, 2026-11-05..07). The critical path is `test_gates_task_portable`
(~320 s), so more jobs buy little. `NS_GATES_TOOL_JOBS=1` runs the exact serial CI command. The
`-j 8` run also showed `test_boot_signature_provenance` reading two different live-checkout
hashes while siblings ran, so that module runs alone after the pool (`--serial`,
`GATES_TOOL_SERIAL_MODULES` in gates.sh). Any module found to read live checkout state belongs
on that list.
CI keeps the serial single-interpreter run, which is the only place a cross-module order dependency
can show.

## Required instrument receipts

Opt in per diagnostic with `--require-arming 'NS_NAME;;NS_OTHER'`, or
`REQUIRE_ARMING=NS_NAME;;NS_OTHER` in its profile. Each exact instrument name must
emit a complete `[ARM] NAME ARMED (precondition: ...)` line in this run's fresh
`boot.log`. Missing, unresolved, refused, NOT-REQUESTED, truncated, or conflicting
receipts fail with exit 3 **before** marker assertions can report PASS. Repeated
consistent ARMED snapshots are allowed. The retained `verdict` includes the required
names and receipt result. `--gui` suppresses inherited requirements unless the CLI
explicitly supplies them, as it does for inherited marker assertions. `--gui-with-vnc` does
**not** suppress them: a watched run is still the measured run.

The owner must initialize its instrument and register emission independently of the
measured lane. An armed-but-unused owner then reports ARMED; a required lazy owner
whose accessor never runs fails as missing. No instruments are discovered globally:
an unnamed owner is outside this contract. An empty profile value clears inherited
requirements; do not use it when receipt evidence is required.

An ARMED receipt proves only the owner's reported arming state at emission time.
It does **not** prove observation liveness, successful shutdown, or receipt emission
by all owners. Keep the separate `--reached` witness for absence claims. A callback
bypassed by `_Exit`, a crash, or forced termination yields missing evidence unless
an earlier receipt exists; this gate does not distinguish startup and final snapshots.
Existing marker-based timeout verdicts are unchanged. With receipts alone and no
marker assertions, the child's status stands (`verdict=NONE` plus the receipt result).

Owners should emit while their objects and output stream are alive. The optional
C++ registry sweep holds raw pointers, has no deregistration, and requires live
process-lifetime objects; this gate neither calls that sweep nor changes its lifetime
contract. Retained logs may also be checked offline:

```sh
python3 SheepShaver/tools/ss-arming-receipts.py /path/to/boot.log --require NS_NAME
```

Offline checking assumes the caller owns the log's run provenance; it cannot authenticate
an arbitrary log. The automatic `test-tools-ci` gate compiles a native fixture using
real `Arming` and normal exit emission, then checks omitted callbacks, never-created
owners, bypassed exit handlers and unresolved/refused states without launching a guest.

## Anatomy of a slot

```
/tmp/ss-slots/slotN/
  lock/        # mkdir-based mutex — EXISTS while leased; wrapper_pid inside names
               #   this exact live claim so an older retained lease cannot steal it
  lease        # key=value record: wrapper_pid, emu_pid, label, start, rundir, env;
               #   exit_status/end appended on release; reaped_* appended by the reaper
  runs/<ts>.<pid>/
    prefs        # generated per-run prefs
    lease.snapshot # completed exact lease, copied after exit_status/end and before
                   # slot unlock; survives mutable slot lease replacement (#2339)
    boot.log     # emulator stdout+stderr (term-dump lands here)
                 #   NS_SLOT_STREAM_BOOTLOG=1 also copies it to the caller's stderr; after
                 #   the emulator exits the wrapper lets that copy catch up to the log's
                 #   final size, waiting no longer than a 2 s deadline plus one 0.1 s poll (then it
                 #   stops it), so the last
                 #   lines are not lost and a stuck reader cannot hold teardown or the
                 #   lease; with streaming off there is no follower and no wait (#2965)
    verdict      # retained adjudication: the exact EXPECT:/BOOT-VERDICT: lines
                 #   printed to stdout, plus the patterns, counts, verdict and
                 #   exit code. `verdict=NONE` means no --expect/--absent was
                 #   given, NOT that retention failed. Telemetry only: it never
                 #   changes stdout or the exit status, and a write failure is
                 #   silent, so its ABSENCE is never evidence about the run.
    jit_diag.log # NS_JIT_DIAG_LOG, forced per-slot (created lazily by the JIT)
    crash-report-<pid>.ips  # copy of the macOS ReportCrash report for THIS emu_pid (#1608)
    launch       # key=value provenance record: boot_sig=<12hex> + the env used
    host-conditions # [before]/[after] snapshots: uptime/load, low_power_mode,
                 #   `pmset -g batt` and `pmset -g therm` lines (#1608). A missing
                 #   command is written `unavailable`. Two point samples: it cannot
                 #   show throttling that began and ended mid-run. --dry-run writes
                 #   [before] only; ss-visual-capture.py retains it into --out.
    *.dsk        # per-run copies of any template 'disk' images
    ata-clone-*  # optional --clone-ata COW image; retained/reaped with this run
```

**Completed lease retention ([#2339](https://github.com/khawkins98/NewSheep/issues/2339)):** the wrapper atomically publishes
`runs/<ts>.<pid>/lease.snapshot` before releasing the slot, after appending `end`
and `exit_status`. It checks the lock owner and the original wrapper PID, start,
run directory and emulator PID before completing the lease, and checks the private
copy again before publication. A delayed cleanup cannot adopt a successor lease.
`--retain-to` includes the snapshot; ordinary run pruning still applies.

The status describes wrapper/child termination, not guest success: a pre-exec
refusal can have `end` and `exit_status=preexec-identity-failed` with no `emu_pid`,
and interruption records `exit_status=interrupted`. `--dry-run` writes no completed
snapshot. A failure before lease publication also writes none. Retention failures
are soft and do not change the wrapper status; a missing snapshot is unavailable
evidence, never an invitation to copy the mutable slot lease without identity checks.

Slot acquisition, including a replacement of a stale claim, refuses with exit2 if
`lock/wrapper_pid` cannot be written ([#2374](https://github.com/khawkins98/NewSheep/issues/2374)). It reports the failing path before
assigning the slot or launching the payload; check filesystem space, permissions
and that path's type. A failed creator may leave an anonymous claim: this refusal
does not change generation-aware release or reclaim. Host-exclusive owner writes
already abort under their direct `set -e` call; their anonymous/partial-claim
cleanup remains a separate limit.

**macOS crash reports (`crash-report-<pid>.ips`, [#1608](https://github.com/khawkins98/NewSheep/issues/1608)):** when the emulator dies,
ReportCrash writes `SheepShaver-<date>.ips` (symbolised per-thread backtraces, exception
codes, VM region map) to `~/Library/Logs/DiagnosticReports/`. None of it reaches `boot.log`,
and if our own fault handler never ran (`abort()`, a crash on another thread, a double fault)
`boot.log` has no fault line at all. After the emulator exits the wrapper copies any report
whose body `pid` equals the run's `emu_pid` **and** whose `captureTime` is at or after the
launch into the run dir, and prints `ss-slot-boot: macOS crash report retained -> <path>` on
stderr. It matches by pid, never by recency, because the reports directory is shared by every
agent on the host; the originals are only read.

- It polls for up to `NS_SLOT_CRASH_REPORT_WAIT` seconds (default 15) after a signal death
  that was not the wrapper's own. With a timeout, that is any status above 128 except 137
  (our KILL after the TERM grace; our TERM is already shown as 124), e.g. an emulator SIGBUS
  (138), SIGSEGV (139) or SIGABRT (134) during the grace. Without a timeout, every status
  above 128 counts, including a third party's TERM (143) or a SIGPIPE (141): the wrapper
  cannot tell who sent it, so it waits and may print the "none" line. ReportCrash can take
  9 s or more to write. The slot lease is therefore held up to 15 s longer after an
  unexpected signal death. A match needs the body `pid`, a `procName` of SheepShaver (when
  present) and a capture time between launch and now. A clean, plain nonzero or
  wrapper-signalled exit gets one immediate scan and no wait.
- A searched directory that cannot be listed (the 2026-11-12 "Operation not permitted"
  that silently dropped every report for 12 hours; `/Library/Logs/DiagnosticReports` is
  `root:_analyticsusers` 770, so it is always unreadable for other users) gets its own
  `ss-slot-boot: WARNING crash-report directory UNUSABLE: <dir>: ...` line, and the usable
  directories are still polled. Only when every existing directory is unreadable does the
  wrapper skip the wait and print `every reports directory is unreadable`. The wrapper only
  reads these directories. `launch` records `crash_report=captured|none-after-Ns|dir-unreadable`
  after such a death and nothing after a clean run.
- After such a signal death with no match it prints
  `ss-slot-boot: no macOS crash report found for emu_pid=N after Ns (...)`. That line is
  not proof there was no crash: reporting may be disabled, slower than the wait, or not
  apply (SIGKILL writes no report).
- `NS_SLOT_CRASH_REPORT_DIRS` (colon-separated) replaces the searched directories
  (default `~/Library/Logs/DiagnosticReports:/Library/Logs/DiagnosticReports`); tests use it.
- Telemetry only: nothing here changes `EXIT=` or the verdict. `ss-visual-capture.py`
  copies `crash-report-*.ips` into `--out` and lists it in `manifest.json`.

**Boot-provenance stamp (`[BOOT-SIG]`):** every slot boot now computes and logs a short
12-hex signature via `SheepShaver/tools/boot-signature.sh`. The signature is a hash of
(SheepShaver binary md5 + ROM md5 + sorted behavioral env flags + normalized prefs md5 +
canonical ATA source identity). It
deliberately **excludes read-only diagnostic probes** (`NS_M18_REACH`, `NS_PROBE_PC`,
`NS_M18_PAGED_READ`, `NS_M18_DECODE_TRACE`, etc.) so two boots that differ only in which
probes are active share the same `[BOOT-SIG]` — they are behaviorally identical. Per-run
isolation coordinates (`HOME`, `NS_JIT_DIAG_LOG`, `NS_WINDOW_TITLE`, assigned VNC port,
run-local prefs/disk paths, and a disposable ATA copy path) are normalized or excluded.
For managed media, `sheep boot` supplies the stable source path/size/mtime plus logical asset
name; it does not hash a multi-hundred-MiB image on every diagnostic launch. The stamp
appears in `boot.log` as:

```
[BOOT-SIG]=<12hex> (build+rom+flags+prefs; excludes read-only probes)
```

and is recorded as `boot_sig=<12hex>` in the per-run `launch` file. That file also persists
`binary_md5`, `rom_md5`, `env_hash`, `prefs_md5`, `prefs_file_md5`, and `ata_identity_hash` **at launch**.
`prefs_md5` is the normalized behavioral-preferences component folded into `boot_sig`; it
removes run-local paths and must stay stable across equivalent isolated slots. `prefs_file_md5`
is a separate digest of the exact generated preferences bytes for custody joins; it is **not**
folded into `boot_sig`. Historical launch records without `prefs_file_md5` are unmeasured for an
exact raw-preferences join, even if their normalized `prefs_md5` is present.
`boot-signature.sh --compare RUN_A RUN_B` reads those historical values; it never re-hashes
the current binary at a reused path and mislabels today's build as an old run. Use it as the first
consistency check when two runs disagree: **a differing SIG means different build, ROM,
media/prefs, or behavioral flags** — the measurement comparison is invalid until the SIG matches.

### "Was this the same CODE?" — `src_tree_hash`, not `binary_md5` ([#1357](https://github.com/khawkins98/NewSheep/issues/1357))

⛔ **A differing `binary_md5` does NOT mean different code.** Before [#1957](https://github.com/khawkins98/NewSheep/issues/1957) the build was
not bit-reproducible: [#1351](https://github.com/khawkins98/NewSheep/issues/1351) found **four** distinct `binary_md5`s built from **one**
`SheepShaver/src` tree, so comparing two runs on `binary_md5` alone mis-attributes the
difference. Since [#1957](https://github.com/khawkins98/NewSheep/issues/1957) a clean rebuild of one commit **in the same directory** reproduces
`binary_md5`/`sha256` exactly; see [build reproducibility](#build-reproducibility-and-binary_build_id-1957)
for what still changes it. These `launch` fields answer the provenance questions the aggregate
SIG cannot:

| field | question it answers |
|---|---|
| `src_tree_hash` + `src_tree_scope` | **same repository source set?** Scope `ss-src-shared-v2` covers `SheepShaver/src` **and** `shared` as they exist on disk, including uncommitted and non-ignored untracked files. The hash is a canonical Git tree with entries `SheepShaver-src` and `shared`. Compare only matching, understood scopes and binary-repository origins. |
| `src_tree_dirty` | `yes` ⇒ that source is **not** in git at any commit; `git show` on `git_head` will not show what ran. |
| `src_tree_from` | `binary-repo` = the hash describes the checkout the **binary** lives in; `launcher-repo` = the binary is outside any checkout (an archived artefact) and the hash describes only the launcher. Never read the hash without this. |
| `binary_build_id` | **same loaded build?** ([#1957](https://github.com/khawkins98/NewSheep/issues/1957)) `macho-loaded-v1:<sha256>` of what dyld maps (code, data, dylib commands, fixups), excluding the checkout-path debug map, `LC_UUID` and the code signature. Equal across a rebuild in another directory where `binary_md5` differs. `unmeasured` or absent (pre-[#1957](https://github.com/khawkins98/NewSheep/issues/1957) record, non-Mach-O) is UNRECORDED, never "same". Not folded into `boot_sig`. |
| `instr_env_hash` + `instr_env` | **were the same instruments armed?** The `NS_*` surface only — read-only probes **included** (unlike `env_hash`, which drops them because they do not change behaviour), per-run `HOME`/log/window paths excluded, so it is comparable across campaigns and slots. |

`git_head` alone was not enough: two of the three boots behind [#1340](https://github.com/khawkins98/NewSheep/issues/1340)'s published census
number ran at `git_head=fe9035a15`, the commit *before* the patch they were measuring, with
that patch uncommitted. `git_dirty` / `git_dirty_files` / `git_dirty_hash` now sit beside
`git_head` and say so repo-wide (`src_tree_dirty` is the same fact scoped to the emulator source).

`--compare` prints these first, as `SAME CODE:` / `DIFFERENT CODE:` / `SAME CODE: UNRECORDED`
(a boot archived before [#1357](https://github.com/khawkins98/NewSheep/issues/1357) has no `src_tree_hash`, which is a third state, not "same"), plus
an `INSTRUMENT DELTA:` naming each `NS_*` knob that differs — the delta [#1351](https://github.com/khawkins98/NewSheep/issues/1351) had to recover
from launch lines by hand.

**Scope migration ([#1382](https://github.com/khawkins98/NewSheep/issues/1382)).** Records without `src_tree_scope` cover only `SheepShaver/src`
(`legacy-ss-src-v1`); they do not hash the contents behind its shared-source symlinks.
Old/new scopes and unknown future scopes report `SAME CODE: UNKNOWN` / incomparable, even
when their hash strings match. Two legacy records retain an explicit limited-scope warning.
A failed working-tree read leaves the source hash `unknown`, even when HEAD is readable;
committed contents cannot substitute for files the observer could not read. The aggregate
`boot_sig` contract is unchanged; matching launch signatures do not override an unknown
source comparison.

**Compiled-root audit (49c358dca).** All 93 tracked symlinks under `SheepShaver/src` resolve
inside `shared`; the Unix `Makefile.in`/`configure.ac` select sources within those two trees,
including direct `shared/include` dependencies. As an independent check, 146 existing compiler
dependency files from the primary checkout's macOS/AArch64-JIT/SDL build listed repository
inputs only under those two roots. That dependency sample does not verify every configure
variant. This defines a conservative repository source set, not a complete build identity: ignored generated files,
configure flags, external SDKs/libraries, and whether the binary was rebuilt are not certified.
`binary-repo` establishes location, not a cryptographic binding between binary and sources.

### Build reproducibility and `binary_build_id` ([#1957](https://github.com/khawkins98/NewSheep/issues/1957))

Measured 2026-09-23 on macOS arm64, Apple clang 17, ld64, from `2519a397d` plus the [#1957](https://github.com/khawkins98/NewSheep/issues/1957)
change. Every build was a clean `make build-ss` after `rm -rf src/Unix/obj`:

| builds compared | whole-file `sha256` | `binary_build_id` |
|---|---|---|
| same directory, twice, no ccache | identical | identical |
| same directory, ccache cold and warm (150/150 hits) vs no ccache | identical | identical |
| a different checkout directory | **differs** (82,507 bytes) | identical |

Before the change, two same-directory builds differed in 2,200 bytes. Three sources caused them, all removed:

- `__DATE__ " " __TIME__` in `ns_detlog.cpp` (2 bytes in `__TEXT,__const`). The detlog header's
  `build` field is now the fixed string `no-build-date (#1957)`. The `--help` "Build Date" line is gone.
- The **modification time of each object file** that ld64 writes into its `N_OSO` debug-map
  stab (144 entries, 145 `nlist` bytes). The link now runs under `ZERO_AR_DATE=1`
  (`src/Unix/Makefile.in`), so the value is 0.
- `LC_UUID` (16 bytes) and the ad-hoc code signature (2,037 bytes). Both are derived from the
  output, so they changed only because the first two did. Both are kept, and both are now
  deterministic. Nothing in the tree reads the UUID. `host-atos` passes an explicit `-l`
  load address.

**What still differs across directories.** With `-g`, `N_OSO` and `N_SO` hold absolute paths to
the checkout's objects and sources. The different string-table size then moves `__LINKEDIT`, and
with it the UUID and the signature. `-Wl,-oso_prefix` would remove those paths, but it was measured
to break `atos` and `dsymutil` file:line lookup outside the build directory, so it is not used.
`binary_build_id` (`SheepShaver/tools/build-identity`) hashes what dyld loads and ignores exactly
those regions. It is recorded **beside** the existing fields and never replaces them:

- `binary_build_id=` in the `launch` record, as a `boot-signature.sh` component (not in `boot_sig`)
- `build_identity` in each `tools/gates.sh` receipt binary observation
- `build.build_identity` in `sheep baseline` evidence

In every case `sha256`/`binary_md5` still means the whole file. `--compare` prints
`SAME BUILD` / `DIFFERENT BUILD` / `SAME BUILD: UNRECORDED`.

**Limits.** Equal `binary_build_id` means equal loaded bytes. It does not establish the same
source (use `src_tree_hash`), the same dylib contents (only their install names and versions),
or equal debug info. Fat, 32-bit and ELF binaries are UNMEASURED. Other toolchains, SDKs or
configure flags produce a different build, and neither field hides that.

⚠ **Symbolicating an archived binary.** With the object time zeroed, `atos`, `dsymutil` and
`lldb` can no longer tell that an object file changed after the link. Rebuilding the checkout and
then symbolicating an *older* archived binary can therefore read the new objects' debug info
without a warning. To keep an archived binary symbolicable, run `dsymutil SheepShaver` when you
archive it and keep the `.dSYM` next to it. `atos` and `dsymutil` were checked with the zeroed
time and both still resolve file:line (`ns_detlog_init_from_env` → `ns_detlog.cpp:192`, zero
dsymutil warnings). `lldb` was not checked: it crashed at `target create` in the measuring
environment even on a control binary.

To compute the signature without running a boot (e.g. to verify two branches match):

```bash
SheepShaver/tools/boot-signature.sh --binary /path/to/SheepShaver \
    --env 'NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 ...'
# prints a human-readable breakdown + [BOOT-SIG]=<12hex>
```

**The window says which boot it is.** `--label` is not only a lease field: it becomes the
emulator's window title as `slot N · #ISSUE · <branch> · <label>`, so a screen with several
instances on it — two slots, an e2e run, your own VM — is readable at a glance, and a window maps
back to its rundir and to the work that launched it. The branch is whatever is checked out where
the `--binary` lives (absent outside a git checkout; `@<sha>` when detached). The issue comes from
an explicit `#2043`, `i2043` or `pr2043` in the label, else from the branch, where a leading
`2043-` path segment also counts (`fix/2043-x`); with neither the title shows `#?`. A bare number
in a label is deliberately ignored — profile names carry Mac OS versions (`-921`), dates and
timeouts — so **to name your issue, put `i<N>` or `#<N>` in `--label`**. The e2e harness uses
the same shape, `e2e · #ISSUE · <branch> · <script>`. A profile with no `LABEL=` uses the profile name
rather than the generic `diag`. Delivered as
`NS_WINDOW_TITLE` (env, so it reaches a caller-supplied `--prefs` template too) and suppressed
whenever you have already said what the title should be: an explicit `--env NS_WINDOW_TITLE=…`,
`--unset NS_WINDOW_TITLE`, or a template with its own `title` line. `--print-resolved` reports
the value under `env_perslot`, or a `window_title_suppressed=<reason>` line when it stood down.

Isolation provided per run: own prefs (`--prefs`), own diag log
(`NS_JIT_DIAG_LOG`), own disk copies, and `HOME=<rundir>` for the emulator process —
on macOS the emulator writes NVRAM to `$HOME/.sheepshaver_nvram` regardless of
`--prefs` (a periodic watchdog thread saves it), so without the HOME redirect two
concurrent instances would race on the user's NVRAM file. Override with
`--env HOME=...` only if you know you need the real home dir. The RPC socket
(`/tmp/sheepshaver-<pid>`) is already per-PID; SDL coreaudio/Metal handle concurrent
instances fine (verified in the acceptance run).

An ATA image supplied through `NS_M18_ATA_IMAGE` is shared unless `--clone-ata` is
requested. With that flag, the wrapper resolves the final repeated value, creates a
copy-on-write clone only after it owns the run directory, and appends the clone as the
last environment assignment. `launch` and `lease` record `ata_clone_source`,
`ata_clone_path`, `ata_clone_method`, and the source's size, mtime, and filesystem file ID.
Those lightweight fields expose accidental source drift without hashing a multi-GB disk;
they are provenance, not a content digest. `BOOT-SIG` uses the resolved source path rather
than the run-local clone path, so parallel arms cloned from the same source remain directly
comparable. `--print-resolved --clone-ata` remains a pure
query: it reports `clone_ata=1` and `clone_ata_source=...` without acquiring a slot,
creating a directory, or cloning data. Missing/non-file sources fail at launch, as does
a filesystem without either APFS clonefile or GNU reflink support; there is deliberately
no ordinary-copy fallback.

> ⚠ **THE RUN DIRECTORY IS TEMPORARY, AND `boot.log` IS THE MEASUREMENT ([#1349](https://github.com/khawkins98/NewSheep/issues/1349)).** Every census
> line, witness count and `[NW-VM-SHADOW]` receipt a write-up quotes is in `<RUNDIR>/boot.log`,
> and this slot is pruned (see below) by the next boot that reuses it. **Copy what you cite into
> your own evidence directory before you finish** — `<RUNDIR>/boot.log`, `jit_diag.log`, and
> `launch` (which carries `rom_md5`/`boot_sig`, the arm's identity). `ss-visual-capture.py` now
> does this for you: its `--out` directory receives all five text records automatically, and
> `manifest.json` records which ones it got. An agent nearly shipped an evidence directory
> holding only PNGs and a manifest, with the measurement left behind in a directory about to be
> deleted; PR [#1343](https://github.com/khawkins98/NewSheep/issues/1343)'s evidence dir contains a hand-copied `boot.log` and never said so.

Before creating a run, the wrapper prunes old run directories in that slot after 60 minutes
(`SS_RUN_RETENTION_MIN`; `0` disables pruning) and refuses to start below 512 MB free.
`--retain-to DIR` (or `SS_RUN_RETAIN_DIR`) copies the finished run directory, minus disk
images, to `DIR/<run-dir-name>/` when the wrapper exits, including the `verdict` file ([#2293](https://github.com/khawkins98/NewSheep/issues/2293)).
Use it whenever you score a run later than the next boot on that slot could prune it. The
free-space check prevents an already-low-volume launch, but it is not a reservation: several
live COW images can still consume private blocks concurrently. Keep the arms bounded and
monitor the volume during long write-heavy runs. The reaper deletes `ata-clone-*` files
regardless of the source filename's suffix while retaining the diagnostic logs.

### Do not edit ANY shell script while a run is executing it

Bash does not load a script into memory: it reads and parses it incrementally, keeping a byte
offset into the file. Editing the file in place shifts every byte after the edit, and the running
shell then resumes parsing at its old offset -- in the middle of whatever text now lives there. The
run fails somewhere unrelated to your edit, at a time unrelated to your edit, with an error that
describes neither. A completed script that passes `bash -n` proves nothing about the process that
was already reading the previous bytes.

This is a property of **bash**, not of any one tool, so it is true of **every shell script in this
repository** -- `ss-slot-boot.sh`, `qemu-rig.sh`, `ss-reap.sh`, the gate wrappers, all of them.
Measured instances:

- `ss-slot-boot.sh` edited mid-boot: a failure during teardown, long after the edit.
- `qemu-rig.sh` edited mid-suite: the suite reported `KeyError: 'cap_held'` -- a Python traceback
  in a different tool, which sent the reader looking for a bug that did not exist.
- Direct demonstration (VERIFIED 2026-09-12, bash 3.2.57 / macOS arm64): a script whose body was
  `sleep 2` followed by 200 lines and a final `echo "TAIL RAN"` was overwritten during the sleep
  with a two-line file ending `echo SHORT`. The already-running process printed **`SHORT`**. It
  executed a line that was not in the script it was started with, and never reached its own tail.

The rule: **wait for the run to finish, or edit a copy.** Before editing a script, check nothing is
running it (`ss-reap.sh --list` for slot runs; `pgrep -f <script>` otherwise). If you must change a
script that is in use, copy it to a new path and edit the copy -- the running process keeps reading
the original inode, so a copy is safe where an in-place edit is not. Python tools are not exposed
this way (CPython reads the whole module before executing it), but a Python tool that *shells out*
to a script you are editing is.

## The reaper: `ss-reap.sh`

The reaper repairs stale ownership and removes retained per-run disk copies. It is not the way to
stop a healthy run: a live wrapper keeps its lease. If the wrapper is dead, the default reaper may
SIGTERM its verified orphan emulator; `--all` instead applies [#1089](https://github.com/khawkins98/NewSheep/issues/1089)'s extra spare-live guard. Normal
slot acquisition self-heals a claim whose wrapper and emulator are both provably dead.

```bash
sheep runs [--watch]        # READ-ONLY glance: running emulators only, by window title (#2207)
ss-reap.sh --list           # READ-ONLY census: what is running, how old, whose (#1349)
ss-reap.sh                  # release stale/orphaned leases; healthy runs are spared
ss-reap.sh --max-age 300    # also reap leases >300s old with a dead-or-zombie emulator
ss-reap.sh --dry-run        # report only
```

### `sheep runs`: which windows are whose, right now

One row per **running** emulator — slot runs (including `make e2e`) and unleased ones such as `make e2e-oldworld` or `make e2e-bench` — headed by the
same `slot N · #ISSUE · branch · label` title its window shows, then the elapsed time against its
timeout (`OVER` once past it), the process that launched it and the directory it ran in (for an
agent, its worktree), and the last line of its boot log. `--watch [SECS]`
redraws it as a live board; `--tail SLOT` follows one slot's `boot.log`; `--json` prints the board
once as one JSON object (schema `sheep-runs/1`) for other readers, such as SheepStation ([#2207](https://github.com/khawkins98/NewSheep/issues/2207)). It is read-only in the
same sense as `--list` below (no signals, no writes under the slot root, no VNC, no captures), so
run it whenever. Below the live rows it lists **slot runs that ended in the last 15 minutes**:
how each ended (timed out, emulator exit code, BOOT-VERDICT, or "no verdict" for a run stopped by a
signal) and `DSErrCode [$AF0]` from its `[UI-AUTH]` exit samples, parsed by `ss-screen-verdict.py`:
`BOMB 0002 dsAddressErr, last 000a`, `no error sampled` (samples are 100 ms apart, and this is not
a screen verdict), or `unmeasured` with the reason. A run that never armed `NS_UI_AUTH=1`, or whose
snapshot was unavailable, is never shown as error-free. A running row that armed UI-AUTH shows its
`$AF0` live from the emulator's `[UI-AUTH] AF0-LIVE` lines ([#2235](https://github.com/khawkins98/NewSheep/issues/2235)), and an ended run with no exit
block falls back to those lines, labelled so. Older, orphaned or PID-reused slots are `--list`'s.

### `--list`: what is running, and is it mine?

**Run this first when you arrive cold.** It signals nothing, releases nothing and deletes
nothing, so it is safe at any moment on a shared host — including during someone else's slot boot
(such as `make e2e`) and during unleased `make e2e-oldworld` / `make e2e-bench` runs. It refuses to be combined with `--all`/`--dry-run`/`--max-age`, so its output
can never be misread as a reap plan.

For every slot it prints the label, the wrapper pid and its liveness, **the wrapper's parent**
(`sheep boot …`, `ss-visual-capture.py --label …`, `fleet-boot.py` — which is what actually
identifies a run), the emulator pid and whether that pid is still the launched binary (same name,
and, for leases that record `emu_start=`, not more than 5 s younger than it: a reused pid started
later and fails both here and in the reaper's kill check, [#2246](https://github.com/khawkins98/NewSheep/issues/2246)), the run
directory, the recorded timeout, and one state word:

| State | Meaning |
|---|---|
| `LIVE` | wrapper and emulator both alive — leave it alone |
| `ORPHAN-WRAPPER` | wrapper alive, **emulator gone**: the boot is over and the wrapper did not exit. Plain `ss-reap.sh` will not clear it — see below |
| `ORPHAN-EMU` | wrapper dead, emulator alive — plain `ss-reap.sh` reaps this one |
| `FINISHED` | both dead; reapable, and slot acquisition self-heals it |
| `FREE` | no lock, no lease |

It then lists live emulators holding **no** lease, and live `ss-visual-capture.py` wrappers with
their resident time (`etime`), so nothing on the host is invisible.

Ownership is reported as **evidence, not a verdict**: the process user, the age, the binary path
(i.e. *which checkout* — the discriminator that actually works when every agent has its own
worktree), and the parent command line. It says `THIS-SESSION` only for a wrapper that is
genuinely a descendant of the `ss-reap.sh` you just ran, and `SAME CHECKOUT` when the lease's
binary lives under the same tree as that `ss-reap.sh`. Two agents under one Unix account are not
distinguishable by user id and this tool does not pretend otherwise — but those facts are exactly
what you would otherwise hand-walk out of `/tmp/ss-slots/*/lease` plus `ps`, which is how the
last two orphans were identified.

### When the wrapper outlives its emulator (`ORPHAN-WRAPPER`)

Measured twice on 2026-09-11: an `ss-visual-capture.py` run still resident after **7h36m**,
having already printed `SCREEN-VERDICT: PARK`, with the emulator long gone; and pid 19991
(label `i1300-fe06-b2`) **3h39m** into a **150 s** timeout. The non-exit bug behind both was
fixed in [#1322](https://github.com/khawkins98/NewSheep/issues/1322) (a non-daemon twisted reactor blocked `SystemExit`), so new ones of that exact
kind should not appear.

The reaper cannot clear one, and that is deliberate: it spares a slot whose lock owner is alive,
which is precisely how it avoids killing a healthy run. So the answer is manual and targeted:

1. `ss-reap.sh --list` — confirm the state is `ORPHAN-WRAPPER` (emulator `GONE`) and that the
   age is far past the lease's `timeout=`.
2. Confirm it is yours from the binary path and the parent command line. **If you cannot, leave
   it alone**: an orphan wrapper holds one slot and nothing else, and its own timeout may still
   be running.
3. `kill <wrapper_pid>` — the exact pid printed by `--list`, **never** a process name.
4. `ss-reap.sh` — releases the now-free slot.

`--all` is a compatibility sweep across all slots, not “kill all”: since [#1089](https://github.com/khawkins98/NewSheep/issues/1089) it spares a recorded
non-zombie emulator PID that still answers `kill -0` and matches the expected process name, even if
its wrapper is gone. Zombies are dead ownership in every mode and are reapable. Ordinary cleanup
gains nothing from `--all`.
In every mode the reaper verifies recorded process identity before signaling, keeps logs, and
deletes retained per-run `*.dsk`/`*.img` and `ata-clone-*` copies to reclaim space.

## 9.2.1-era profiles refuse Mac OS 9.2.2 media ([#2642](https://github.com/khawkins98/NewSheep/issues/2642))

`ss-slot-boot.sh` refuses, before boot, a profile whose own `EXPECT=` declares
`[SYSV] osVersion=0x0921` (`heavy-ata-aim-addbus`, `heavy-finder*`, `newworld-e2e` and
their children) when the launch's media is Mac OS 9.2.2. Those 9.2.1-era v02.27 recipes lack
the supported v02.28 Coherent configuration (which superseded the pre-[#3509](https://github.com/khawkins98/NewSheep/issues/3509) NK-window split)
and the `#3451` product VM policy, so an installed 9.2.2 disk hangs before `[SYSV]`
([#2642](https://github.com/khawkins98/NewSheep/issues/2642)) or boots into the failed-VM state ([#1897](https://github.com/khawkins98/NewSheep/issues/1897)): a VOID run that looks like a guest bug.
Copied evidence rigs in the dumps root (`NS_DUMPS_DIR`) do exactly this; do not reuse them.

- **How 9.2.2 media is identified** (`tools/ss-media-release.py`, read-only, about 0.2 s): the
  prefs `rom` file is the registered v02.28 ROM (`rom-newworld-922`, size + MD5), or the
  blessed System Folder of `NS_M18_ATA_IMAGE`, `NS_M18_ATAPI_IMAGE` or a prefs `disk`/`cdrom`
  image holds a v02.28 ROM (the reader `sheep boot --system` uses). Only universal 9.2.2 media
  carries v02.28.
- **Limits.** The trigger is the profile's declared System, so a CLI `--expect` does not move
  it, and profiles declaring 0x0922 (`newworld-audio`, `newworld-e2e-v0228`, the installer
  and product profiles) or nothing (`heavy-finder-v0227-vmon`) are untouched. Media the helper
  cannot classify (an unblessed volume, `/dev/fd/N`, an unreadable image) is let through: the
  guard fails open.
- **Use instead:** `sheep boot --system <installed.dsk>` for an installed disk,
  `make -C SheepShaver e2e-installed-target SYSTEM=<installed.dsk>` for the judged check, and
  `make -C SheepShaver e2e-newworld-native-install` to install from the ISO.
- **Escape hatch:** `NS_ALLOW_STALE_PROFILE=1` in the caller's environment, for deliberate
  research on this pairing (such as [#2642](https://github.com/khawkins98/NewSheep/issues/2642)'s single-variable arms). It is read only by the
  wrapper and never reaches the emulator.

## Caveats and rules

- **e2e harness exception**: `make e2e-oldworld`, `make e2e-bench`, and `make e2e-workload`
  run their own isolated configs OUTSIDE the slot system — their emulator has **no lease**.
  (`make e2e` and the other NewWorld slot-based harnesses hold a normal slot lease through
  `ss-slot-boot.sh`.) Do not reap, kill, or otherwise interfere while an e2e run is in flight.
  (`ss-reap.sh` won't touch an unleased PID, but don't "help" with manual kills either.)
- **E2E owns a separate lifecycle.** Writable-volume/HLE/Rust gates allocate unique artifacts and
  implement their own staging, guest-mount, retention, and orphan cleanup contracts. The
  authoritative concurrency rules and exact gate list live in
  [`e2e/README.md`](../e2e/README.md#running-gates-in-parallel-across-slots); do not duplicate them here.
- **User config is sacred**: never touch `~/.sheepshaver_prefs` or boot against the
  user's prefs/disks. Slot boots always use generated per-run prefs, but a path supplied through
  `NS_M18_ATA_IMAGE` is still shared unless the caller requests `--clone-ata` or provides a private
  copy.
- **VNC port allocation**: slot N owns port **5900+N** (slot0→5900 … slot7→5907).
  The wrapper enforces this automatically: if a template enables `vncserver true`, the
  `vncport` line is rewritten to the slot's port. The user's interactive config keeps
  5999. A plain diagnostic boot whose prefs do not enable `vncserver` uses no VNC port at all
  (its SDL window still opens; `nogui` only skips the settings dialog, [#1849](https://github.com/khawkins98/NewSheep/issues/1849)). `--gui-with-vnc` takes the
  same per-slot port as a plain run; `--gui` takes none, because it strips both keys.
- **Release VNC modifiers explicitly**: `vncdotool key meta-w` can leave Meta asserted
  in this setup. Follow modifier chords with `keyup meta` before interpreting a
  highlighted menu title or other modifier state as guest/rendering evidence. Round
  137 proved `keyup meta` alone repainted Finder's `File` title; a mouse click was not
  required. This is a harness contract, not an ATI workaround.
- **Before booting outside the slot system** (you generally shouldn't): run
  `ss-reap.sh --list`, which correlates every live SheepShaver against the slot leases,
  before assuming a process is yours to kill.
- `NS_SLOTS_ROOT` env var relocates the slot tree (default `/tmp/ss-slots`) — useful
  for tests of the protocol itself.
- Slot capacity is 8 concurrent boots; each diagnostic boot holds ~256MB guest RAM, so
  that is also a sensible resource ceiling.
