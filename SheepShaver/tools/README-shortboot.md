# Short VM boot observations ([#1164](https://github.com/khawkins98/NewSheep/issues/1164))

`ss-shortboot.py` captures a bounded, outcome-only boot through `ss-slot-boot.sh`.
It uses the existing private ATA clone, slot and whole-host leases, timeout and
teardown. Exclusive admission uses `ns-boot-lock.sh exclusive`, which queues
behind live exclusive owners, shared tokens and machine-wide benchmark leases.
`--boot-wait` bounds that admission wait (default 7200 seconds); refusal writes
an `UNMEASURED` result without starting the wrapper. `admission.log` retains the
helper's queue/refusal/reclaim receipts. Dead and ownerless locks follow the
helper's existing grace and age policy; the controller adds no reclaim rules.
It records canonical load samples after admission, verifies the live slot lease,
and optionally runs one `/usr/bin/sample` window after VM-shadow publication.
Queue time is excluded from guest log-discovery elapsed times.

The helper owns the admission directory and waits for pipe EOF. The controller
and its slot wrapper retain the writer until wrapper cleanup completes. SIGINT,
SIGTERM and controller errors wait for the bounded wrapper rather than unlocking
under a live run; repeated signals during that drain are ignored. The wrapper's
PID still owns the exact slot identity (the helper PID is separate). A controller
SIGKILL cannot write its final JSON or stop its load monitor, but the surviving
wrapper writer keeps the helper's owner live until it exits; the monitor has a
bounded duration. This is **not** a guarantee of SIGKILL cleanup: killing the
keeper or the entire process session, wrapper crashes with surviving descendants,
and inherited writers held by surviving descendants can leave stale or prolonged
ownership. Reclaim remains the existing helper policy, not proof of media release.
An inherited exclusive admission reuses the parent's ownership; a shared-parent
admission refuses exclusive escalation. No new quiet-host threshold is imposed.

Build the binary in the checkout being measured. For a bounded mechanism
comparison, use the *same* `--binary` path and instrument set on both arms,
with one fresh clone of the same guest-authored medium per arm:

```bash
BIN="$PWD/SheepShaver/src/Unix/SheepShaver"
ATA='/Users/Shared/macemu/fable-e-vm-pair/target-921-vmon-guestwritten-20260903.dsk'
python3 SheepShaver/tools/ss-shortboot.py \
  --binary "$BIN" --ata-image "$ATA" --expected-vm on \
  --out /private/tmp/i1164-control --label i1164-control --timeout 120 \
  --sample-seconds 10 --boot-phases
python3 SheepShaver/tools/ss-shortboot.py \
  --binary "$BIN" --ata-image "$ATA" --expected-vm on \
  --out /private/tmp/i1164-candidate --label i1164-candidate --timeout 120 \
  --env NS_SOME_DEFAULT_OFF_CANDIDATE=1 --sample-seconds 10 --boot-phases
```

For `--expected-vm on` or `off`, the source image must contain a parseable
`'vm  '` record attesting the requested state. An absent record, forced VM-zero
override, or an off image mislabeled on is refused before the boot lock is
taken. For an authentic VM-off arm, pass the
guest-written `target-921-vmoff-guestwritten-20260903.dsk` and
`--expected-vm off`; keep `NS_M18_GUEST_VM_OFF=0`, which lets the guest make the
decision. The `--env` option is repeated **one `KEY=VALUE` per flag**. The
controller prevents overlays that would change the ATA source, force guest VM
state, or alter the time scale.

The Photoshop medium has no authored `'vm  '` record. For that distinct guest
default state use `--expected-vm default-on`; the runner requires the no-record
receipt before launch and a live VM-shadow publication before reporting
`RECORDED`. It labels an arm without publication `UNMEASURED`, never VM-on by
assumption. This is separate from an authored ON record and the artificial
forced VM-zero state.

**A profile-only VM-on arm is not the Finder-reaching recipe.** The
`heavy-finder-v0227-vmon` profile selects the ROM, medium and prefs, but does
not enable the default-off EDP redirect. For a short boot intended to measure
continued Mac OS 9.2.x work after the first nested MemRetry DSI, add both
flags from [`FINDER-VM-ON-RECIPE.md`](../../docs/newworld-boot/FINDER-VM-ON-RECIPE.md):

```text
--env NS_M18_EDP_REDIRECT=1
--env NS_M18_EDP_REDIRECT_ALLOW_IPL_MIRROR=1
```

Keep the same flags on both arms of a mechanism comparison. In the 2026-09-28
Photoshop/default-ON 120 s pair, the profile-only arm stopped advancing the
68k arena after its first nested DSI (one MemRetry token still live at exit),
while the recipe-flag arm advanced the arena through 113/117 one-second windows
and cleared all 1,172 tokens on arena resume. Neither arm reached SYSV/READY;
this is a functional progress distinction, not a boot-time speed ratio. Exact
receipts: `i1164-photoshop-bootdrive-20260928` and
`i1164-photoshop-edp-run-20260928` under `/Users/Shared/macemu/dumps/`.

`--dry-run` asks the wrapper to validate the resolved configuration and write a
launch record without a lease or emulator. The controller's `shortboot.json`
records its binary SHA-256, guest VM resource, exact slot lease and launch
identity, clone source/path, wrapper exit, VM-shadow publication observation,
and first/last guest-authored landmark seen in `boot.log`. The original
`boot.log`, `launch`, `lease`, `host-conditions`, and clone remain in the wrapper
run directory named there. `sample.txt` is optional and is attached only after
the wrapper PID, label, start, run directory, launch, binary and emulator PID
match a live lease.

Use `--boot-phases` on both arms when a 120-second deadline precedes `SYSV`.
It explicitly arms the existing `NS_BOOT_PHASES=1` one-shot guest semantic
timeline. `phase_progress.events` records exact emitted names and monotonic
timestamps for machine setup, JIT/Trampoline, DR68K, ATADisk GetDevConfig,
StartLib primary acceptance, boot-volume read request, mount continuation,
SYSV and Finder. `CENSORED_AT_DEADLINE` names the last *observed* phase when
the wrapper timed out and no sampled guest system error was found;
`STOPPED_BEFORE_FINDER` names an earlier exit. On a recorded current-run log,
the same readable `$AF0` rule as `ss-screen-verdict.py` makes a genuine
`[UI-AUTH]` system-error sample `guest_verdict.status=BOMB` and
`phase_progress.status=BOMB`, even if the wrapper timed out or a later phase
marker exists. The JSON retains `status=RECORDED` for run identity and includes
the exact sampled code and transitions under `guest_verdict.dserr`. A timed-out run
usually has no UI-AUTH exit block (the TERM drain skips it); its `AF0-LIVE` lines are
read instead ([#2245](https://github.com/khawkins98/NewSheep/issues/2245)), `dserr.source` is then `live`, and no error there stays
unmeasured, never clean. `0000` and
`ffff` are initialization/clean values; failed or absent reads never certify
a clean screen. No pixels are captured here, so a non-error sample leaves
`guest_verdict.status=UNMEASURED_NO_SCREEN`. A sampled `$AF0` code proves a
guest error was raised; it does not identify the faulting instruction or prove
that the alert finished drawing. Without a sampled error, no phase line or an
invalid/duplicate line yields `UNMEASURED_PHASE_WITNESS`, never a zero-progress
verdict. A valid slot identity is still required. This signal is
opt-in because its DR block-entry observer and log writes can perturb timing;
compare arms only with the same phase gate, and do not use its timestamps for a
qualified wall-clock speed ratio. A phase proves a guest control-flow point was
visited, not that the task behind it completed. Earlier arms without the gate
remain `UNMEASURED_NOT_ARMED` for this signal.

The landmark names are `DR68K`, VM-shadow installation, accepted boot VCB,
`SYSV`, Finder front app and `READY`. Observation times are when the controller
saw complete log lines (250 ms polling), not precise guest event times. Route
counts, scheduler counts, `program_max` and sampled PCs are deliberately *not*
progress landmarks. `RECORDED` means the run identity is complete; it does not
mean the guest reached Finder or that a speedup is proven. A 120-second arm that
ends before `SYSV` is censored at that bound. Report the first and last positive
landmark and the absent later landmarks explicitly.

This runner records load without waiting for a low-load threshold. It supports
quick route/call-graph and guest-progress triage, not a qualified wall-clock
speed ratio. Use the registered whole-host timing admission and interference
rules in `docs/dev/HOW-WE-WORK.md` before claiming a timing improvement.
