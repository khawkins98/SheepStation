# boot-profiles — named launch profiles for `ss-slot-boot.sh`

A boot profile is a small, committed, self-documenting file that captures a known-good
launch configuration (the gate env set, timeout, label, and optionally a prefs template
and boot-log assertions). Pick a profile by name instead of hand-typing a fragile
`--env 'K=V K=V'` string.

## Why this exists

Hand-typed `--env` strings bit us repeatedly:

- The **space-vs-`;` malformation**: a `;`-joined gate string (`A=1;B=1;C=1`) silently sets
  only the first var to a garbage value, so the boot runs the *wrong* gate config. The
  symptom shows up hours later as a bogus measurement (e.g. "NK_SUPERVISOR gate=0").
- **Un-recorded params**: the exact env that produced a given boot lived only in a per-slot
  lease that the next boot overwrites — reconstructing "what config was that?" from a log
  cost hours.

A named, committed profile fixes both: it is reviewed, reproducible, documents its own
build prerequisite + liveness guard, and every run now also writes a durable per-run
`launch` record (see below).

## Usage

Profiles are explicit recipes, mostly for tests and diagnostics. The supported Mac OS 9.2.2
path needs none: a bare `sheep boot` boots the universal 9.2.2 installer with its own v02.28 ROM
(`newworld-native-product-v0228`), and `sheep boot --optical ISO` / `--system DISK` read the
exact ROM from your own 9.2.2 media. `sheep profiles` groups every profile by support tier.

```sh
# Launch a profile by bare name (resolves to boot-profiles/<name>.profile):
ss-slot-boot.sh --profile heavy-baseline

# Override / overlay after the profile (convention: --profile FIRST, then ad-hoc flags):
ss-slot-boot.sh --profile heavy-baseline --env 'NS_M18_NK_MEM_CARVE=0' --timeout 30

# Print the fully resolved launch config (after INHERIT=) and exit, without booting:
ss-slot-boot.sh --print-resolved --profile heavy-finder

# Preflighted launch of the SUPPORTED arm (9.2.2, v02.28): checks build freshness + every
# declared asset first. Name the profile whenever you add --env; `sheep boot --env ...` with
# no --profile is refused (#2939); it used to run the 9.2.1 heavy-finder rig and could say PASS.
sheep boot --profile newworld-native-product-v0228 --optical <iso-922 path>

# Add --gui for an interactive SDL window (turns off auto-kill timeout):
sheep boot --profile newworld-native-product-v0228 --optical <iso-922 path> --gui

# Advanced 9.2.1/v02.27 HEAVY Finder rig; makes the per-run writable ATA copy itself (#355):
sheep boot --profile heavy-finder

# A path (contains '/' or ends in '.profile') is used as-is instead of resolving a name:
ss-slot-boot.sh --profile ./my-experiment.profile
```

Override semantics: the profile is applied where `--profile` appears in the arg list.
A CLI `--env` given afterward **appends/overlays** its vars on top of the profile's
(later env entries win, per `env(1)`); `--timeout`/`--label`/`--prefs` given afterward
**replace** the profile's value. Always put `--profile` first so your ad-hoc flags win.

The profile's `ENV=` value flows through the **same** space-separated parse and the
anti-`;`-malformed guard as a CLI `--env` — a `;`-joined `ENV=` line in a profile is
rejected loudly, exactly like a bad `--env`.

## `--profile` vs `--prefs` (two different axes)

These are NOT competing "config" flags — they sit on different axes:

- **`--profile`** is the canonical, user-facing launch flag: ONE self-documenting file =
  the whole launch (gate-env + machine + timeout + intent). Reach for this.
- **`--prefs`** is the low-level emulator prefs/machine template (rom/ramsize/machine/disk
  — mirrors SheepShaver's own prefs). A profile's `PREFS=` line *references* one; you rarely
  pass `--prefs` directly. Omitted = built-in newworld default.
- **`--config`** is a DEPRECATED alias for `--prefs` (kept so old callers don't break; it
  prints a one-line deprecation note). Use `--prefs`.

## File format

```
# WHAT:  what this boots and where it gets to (be specific about the frontier/region).
# BUILD: any build prerequisite — a profile only sets env, it cannot fix a binary.
# GUARD: the liveness check to run BEFORE trusting dynamic findings from this boot.
ENV='SPACE separated K=V tokens'   # flows through the --env parse + anti-';' guard
TIMEOUT=15                          # integer seconds before SIGTERM
LABEL='short-label'                 # lease label
# Optional:
INHERIT=other-profile               # build on another profile instead of copy-pasting its ENV
PREFS=/path/to/prefs.template       # maps to --prefs (omit = built-in newworld default)
EXPECT='pat1;;pat2'                 # maps to --expect (';;'-separated)
ABSENT='pat1;;pat2'                 # maps to --absent
REACHED='pat1;;pat2'                # maps to --reached (liveness control for --absent)
ASSETS='name name'                  # logical assets (assets.toml) -- preflighted by `sheep`
ATA_IMAGE=asset-name                # boot disk; `sheep boot` copies it per-run, WRITABLE
SCREEN_EXPECT=PARK                  # FINDER|PARK|PARK_LIVE|BOMB — the screen verdict this arm produces
SCREEN_LIVE_RECT=96,89,448,126      # X,Y,W,H (';;'-separated) the arm repaints while parked
HARNESS_DIAGNOSTICS=0               # suppress wrapper presets/tips for shipping profiles
```

### `SCREEN_EXPECT=` — for the outcomes the log cannot see

`EXPECT=`/`ABSENT=` assert over `boot.log`, and there are two terminal states that log cannot
represent:

- **a guest bomb** (`error type 226`) emits **zero host-log text**, so every "no bomb, I checked
  the log" is a false negative; and
- **a silent park** looks exactly like a boot that has not finished yet.

`SCREEN_EXPECT=` declares which of `FINDER`, `PARK`, `PARK_LIVE` or `BOMB` an arm is known to
end on.
It is inert to `ss-slot-boot.sh` (which adjudicates the log) and is consumed by
`tools/ss-screen-verdict.py`, which classifies the captured frames plus the log and prints
exactly one line:

```
SCREEN-VERDICT: FINDER|PARK|PARK_LIVE|BOMB|CHANGING
```

`BOMB` comes first from the log: if the run's `[UI-AUTH] BYTES field=candidate_AF0` samples
(armed by `NS_UI_AUTH=1`) show `DSErrCode [$AF0]` at any value other than `0000`/`ffff`, the
verdict is `BOMB` whatever the pixels or `[READY]` say, and it is reported even on a profile
whose pixel verdict is refused ([#1969](https://github.com/khawkins98/NewSheep/issues/1969): a half-drawn alert matches no pixel pin). Without
readable samples the tool prints `SCREEN-VERDICT-DSERR: status=unmeasured` and the rules below
decide. `FINDER` comes from `[SYSV] osVersion=` **and** `[READY]` in the log; `BOMB` also from a
settled run of frames matching a pinned bomb-dialog hash; `PARK` from a settled run that is not a pinned
bomb; `CHANGING` from anything unsettled. Against `SCREEN_EXPECT` it exits **0/3/4** — the same
PASS/FAIL/INCONCLUSIVE contract as `BOOT-VERDICT`, and for the same reason: `CHANGING` is not
evidence, so it is never reported as a pass. `ss-visual-capture.py` reads the key from the
profile and runs the classifier itself, so one command captures **and** answers.

### `SCREEN_LIVE_RECT=` and `PARK_LIVE` — for an arm that is parked but repainting

A working video driver repaints even when the guest is going nowhere. That combination has no
name in `FINDER|PARK|BOMB|CHANGING`, and [#1369](https://github.com/khawkins98/NewSheep/issues/1369) created one: fixing the VM-on video bridge left
the canonical VM-on arm parked on the same splash with a live framebuffer, so it could only ever
report `CHANGING` — exit 4, never a pass — on a **correct** boot ([#1370](https://github.com/khawkins98/NewSheep/issues/1370)). A gate that fails on
success is a gate people learn to ignore.

`SCREEN_LIVE_RECT=X,Y,W,H` (repeat with `;;`) declares the region an arm is **measured** to
repaint while making no progress. `ss-visual-capture.py` masks it before hashing, so every frame
carries a `region_sha256` alongside the whole-frame one, and the classifier can answer *did
anything change OUTSIDE the repaint?* When that answer is no **and the capture saw the repaint
happen**, the verdict is `PARK_LIVE`, and `SCREEN_EXPECT=PARK_LIVE` passes.

⚠ Declaring a rect does NOT make `PARK` unreachable, and must not ([#1380](https://github.com/khawkins98/NewSheep/issues/1380)). If no two usable frames
in the capture differ at all, nothing repainted — the verdict is `PARK`, and against
`SCREEN_EXPECT=PARK_LIVE` that is exit **3**, a finding: on the arm that declares the rect it is
what a dead video bridge looks like. Liveness is judged over the whole capture rather than the
settle tail, because three consecutive byte-identical samples are measured, normal behaviour on
the live arm and a tail-only test would flake with the sampling phase.

⚠ This does not weaken "`CHANGING` is never a pass". `PARK_LIVE` is strictly harder to reach:
it still needs N usable frames (a too-short window is still `CHANGING`), everything outside the
rect must be byte-identical (a boot that is really progressing repaints somewhere else, so it
cannot get there), the rect must be declared in the reviewed profile rather than typed at the
prompt, at least 75% of the frame must survive the mask so a rect cannot be widened until
nothing that moves is left inside it, and the capture must have witnessed a repaint. A run with no
declared rect behaves exactly as before.

⚠ Bomb detection needs its own pin under a mask: the whole-frame pin cannot match once the
background repaints. `ss-screen-verdict.py` carries a **masked** bomb pin derived from the same
archived bomb capture, and `test_ss_screen_verdict.py` re-derives it from that PNG so the pin
cannot rot into unreachability. A whole-frame bomb match still outranks the masked path.

⚠ `PARK` means "unchanged across the frames you captured", never "unchanged forever". The v02.28
arm sits on the clean Welcome frame at t=8 s and only raises the bomb dialog by t=15 s, so a
short schedule can call a pre-bomb boot `PARK`. `BOMB` detection is pinned to a **whole-frame
640x480 hash** of the dialog over the Welcome splash; a bomb over a different background will not
match and will report `PARK`. That under-detection is deliberate — a misclassified bomb is worse
than an honest miss, and widening the pin needs a captured bomb on a second background to
measure against, not a guessed hash.

Blank lines and `#` comments are ignored. Quote a VALUE if it contains spaces (ENV almost
always does); one layer of surrounding `'`/`"` is stripped. Unknown keys warn and are
ignored. See `_template.profile` for the annotated convention.

`HARNESS_DIAGNOSTICS=` defaults to `1`. Set it to `0` on a shipping profile to suppress the
slot wrapper's term-dump, deprecated NewWorld alias, ROM-leniency, fixed-timescale, per-run JIT
log, and deep-debugging tips as one policy. A focused acceptance child can set it back to `1`;
a later CLI `--env` can still request an individual observer. This controls harness defaults,
not the user's persisted emulator settings.

### `EXPECT=` also declares which guest OS a pass must show ([#974](https://github.com/khawkins98/NewSheep/issues/974))

`EXPECT` is not only the wrapper's assertion list: since [#974](https://github.com/khawkins98/NewSheep/issues/974) the acceptance harness
(`e2e/run_newworld.py`) **derives** the System a run must prove from the profile's own
`[SYSV] osVersion=0xNNNN` marker, and the expected ROM cutover record from the profile's
`[ROM-COMPAT-CUTOVER] COMMITTED:` marker. The harness used to carry its own per-profile
tables pinning 9.2.x, so a 9.0.4 or 9.1 boot that reached Finder would have been reported
FAIL by our own gate. Consequences when you write a profile:

- **Declare the System your medium actually carries.** If you inherit a parent whose media
  differ from yours, restate `EXPECT` with your own `osVersion` word —
  `heavy-ata-aim-addbus-v0213-904` is the worked example.
- The match stays **exact**, never a wildcard: a 9.2.1 `[SYSV]` under a 9.0.4 profile fails.
- A profile that declares **no** `[SYSV] osVersion=` marker, or two different ones, is
  **refused** by the acceptance gate rather than passed. Diagnostic profiles that never
  reach `[SYSV]` are unaffected — the acceptance gate is not what runs them.
- `sheeplib/lifecycle.py` owns the derivation; `test_sheep_lifecycle.py` tests it offline.

### `INHERIT=` ([#355](https://github.com/khawkins98/NewSheep/issues/355))

The parent is applied **first**, wherever the `INHERIT=` line sits in the file; then the child's own
keys overlay it. Because `ENV` is append-and-later-wins, a var the child repeats takes the child's
value, and `TIMEOUT`/`LABEL`/`PREFS`/`EXPECT`/`ABSENT`/`REACHED`/`ASSETS`/`ATA_IMAGE` given by the
child replace the parent's. Multi-level chains work; **cycles are a hard error (exit 2), not a hang.**

`UNSET='NAME ...'` removes inherited profile values before the child's `ENV=` overlay, **and
since 2026-07-30 it also drops the wrapper's own `ENV_DEFAULTS_CONST` presets** (`NS_TERM_DUMP`,
`NS_NW_TRAMPOLINE`, `NS_ROM_LENIENT`, `NS_TIME_SCALE`). Before that a profile could not refuse a
wrapper default at all, and one of them — `NS_ROM_LENIENT=1`, a NewWorld-ROM-porting diagnostic —
broke the Mac OS 8.6 boot ([#481](https://github.com/khawkins98/NewSheep/issues/481)). "Every boot gets this gate and no profile may refuse it" is not
a defensible default. A dropped preset is logged, so the resolved env is never silently different
from what the profile asked for. It never filters a later CLI `--env`, so the operator remains
authoritative. Prefer explicit `=0` and `=1`
in A/B profiles when the distinction itself is the experiment: `heavy-ata-aim-addbus` pins the
automount control to `0`, while `heavy-finder` pins the treatment to `1`. Use `UNSET=` only when
the absence of an inherited input is intentional.

#### ⚠ EDITING A PARENT SILENTLY RECONFIGURES EVERY CHILD

`INHERIT=` has no versioning and no opt-in per key. **Adding or changing `ASSETS=`, `PREFS=`,
`ATA_IMAGE=` or `EXPECT=` on a parent profile changes every child that does not restate that
key** — including children you did not open, whose own remaining keys may now contradict the
inherited ones.

Measured example (2026-09-02, [#1165](https://github.com/khawkins98/NewSheep/issues/1165)): `newworld-e2e.profile` does `INHERIT=heavy-finder`. When
`heavy-finder` gained an `ASSETS=` line during a ROM default flip, `newworld-e2e` inherited it
while its own `PREFS=newworld-e2e.prefs` still pinned a *different* ROM. `make e2e-newworld` then
failed with

```
INCONCLUSIVE: baseline identity asset(s) are not declared by resolved profile
'newworld-e2e': rom-newworld, trampoline-elf      (exit 4)
```

— which reads like a harness bug and is an inheritance consequence. Restating `ASSETS=` on the
child cleared it; intervention-proven both ways.

**The check, before AND after any parent edit:**

```sh
for p in $(ls SheepShaver/tools/boot-profiles/*.profile); do
  grep -l "INHERIT=<the parent you touched>" "$p"
done
# then, on each child found:
SheepShaver/tools/ss-slot-boot.sh --print-resolved --profile <child>   # diff assets= / prefs= / env
```

A resolved `assets=` that disagrees with the ROM its `prefs=` pins is the failure shape. Related
reporting rule: [`../../../docs/newworld-boot/BOOT-PAIRING-MATRIX.md`](../../../docs/newworld-boot/BOOT-PAIRING-MATRIX.md).

`ss-slot-boot.sh --print-resolved --profile <name>` prints the fully resolved result — profile,
inheritance chain, timeout, every env token, assertions, declared assets — and exits without
booting. Use it whenever you are unsure what a profile actually sets; it is also what `sheep` and
the CI drift-guard read, so there is exactly one parser of this format.

### `ASSETS=` / `ATA_IMAGE=` ([#355](https://github.com/khawkins98/NewSheep/issues/355))

Names from `SheepShaver/tools/assets.toml`. `sheep boot` resolves and identity-checks them *before*
launching, and makes the per-run writable copy of `ATA_IMAGE` (pointing the emulator at the shared
asset would corrupt it). A bare `ss-slot-boot.sh` run accepts-and-ignores both keys, so direct
callers behave exactly as before — including still needing `--env 'NS_M18_ATA_IMAGE=...'` by hand.

## Liveness guard (read before trusting any DYNAMIC finding)

A profile names the frontier it is *meant* to reach, but a build/asset problem can wedge a
boot early. **Before** trusting any dynamic measurement from a boot, confirm it reached the
profile's documented baseline — each profile's own `EXPECT=`/`GUARD:` states it (for
`heavy-baseline`: `program_max=8` + the `[DR68K] first instruction` heartbeat). Early-wedge boots
produced wrong dynamic results.

`sheep boot` front-loads part of this: it verifies build freshness and every declared asset
*before* launching, so an early wedge caused by a stale binary or a missing asset is reported in
seconds rather than misread as a frontier finding.

The per-run `launch` record (written into the run dir next to `boot.log`) pins exactly what
was launched: profile name, the FULL resolved env, timeout, binary, and the source-tree
commit (`git_head`). Check it to confirm the gate set actually applied.

## Profiles

**Support tiers.** `sheep profiles` groups profiles by the ROM asset each one declares
(`sheeplib/profiles.py` `support_tier`), following the
[soft-deprecation policy](../../../docs/newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy):

| Tier | Rule | Examples |
|---|---|---|
| Supported: Mac OS 9.2.2 with its own v02.28 ROM | declares `rom-newworld-922` | `newworld-native-product-v0228`, `newworld-product-v0228`, `newworld-legacy-product-v0228`, `newworld-e2e-v0228` (the `make e2e` acceptance gate), the ATI `*-v0228` siblings |
| Product launcher bases | explicit list; the caller supplies ROM and prefs | `newworld-product-base`, `newworld-product`, `newworld-native-product` |
| Advanced: other NewWorld ROM / Mac OS 9 pairings and diagnostic rigs | any other `rom-newworld*` | `heavy-finder`, `heavy-baseline`, `newworld-e2e` (9.2.1), `newworld-ati-cursor`, the v02.13/v02.21/v02.24 arms |
| Advanced: OldWorld Mac OS 8.6 / ROM 1.1 | declares `rom-oldworld` | `oracle-86-cfm-watch` |
| Research | declares a Copland ROM | `copland-*` |

A tier says which side of the support policy the pinned ROM puts a recipe on. It does not
qualify every overlay in a supported profile, and an advanced profile is not broken.

> ⚠ **This list is hand-maintained and has been wrong before.** It advertised
> `heavy-40-baseline.profile` for weeks after that file was deleted, so following it earned a hard
> `exit 2`; and it credited `heavy-finder` with setting two gates that [#338](https://github.com/khawkins98/NewSheep/issues/338) had already made
> default-ON. The authoritative list is the directory itself — `ls *.profile`, or **`sheep
> profiles`**, which prints each profile's resolved inheritance, gate count, declared assets and
> assertions. Trust that over this prose. (Both errors corrected 2026-07-25, [#355](https://github.com/khawkins98/NewSheep/issues/355).)

- **`heavy-baseline.profile`** — **THE CONTROL** (replaced the deleted `heavy-40-baseline`). The
  HEAVY NewWorld boot with nothing experimental on. Any claim of the form "X changes the boot" must
  be measured against this, never against a hand-typed env string. Asserts `program_max=8` /
  `[DR68K] first instruction`.
- **`heavy-frontier.profile`** — the frontier gate set, and the only env string frontier work should
  type. If you are hand-rolling a 12-flag command line, the profile is stale — fix the profile.
- **`light-contingency.profile`** — same gates but `NS_M18_HEAVY_68K=0` (68k NOT dispatched
  into the live arena). The forge-style contingency; the forge arc was banked NO-GO, so do
  not read a LIGHT boot's progress as a HEAVY result.
- **`heavy-ata-aim-addbus.profile`** — hermetic [#316](https://github.com/khawkins98/NewSheep/issues/316) all-guest acceptance: forces the [#350](https://github.com/khawkins98/NewSheep/issues/350)
  notification HLE off and requires the relocated V=P repair, guest `NativeATAMgr` PB `v2/0x93`,
  ordered `IDENTIFY -> 0x91 -> READ`, a `'BD'` drive-8 VCB, and Finder. No host AddBus scheduler and
  no `driver-ist` materializer. Declares the ATA boot disk via `ATA_IMAGE=`.
- **`heavy-ata-aim-addbus-v0213.profile`** — exact [#436](https://github.com/khawkins98/NewSheep/issues/436) research-ROM arm of the same acceptance.
  It inherits the parent's writable ATA asset, selects the v02.13 prefs/identity and its bounded
  compatibility gates, and must be launched through `sheep boot`; a bare slot launch does not
  materialize `ATA_IMAGE` and therefore cannot establish an ATA/mount wall.
- **`heavy-finder.profile`** — the known-good 9.2.1 HEAVY "boots to a settled Finder desktop"
  recipe ([#324](https://github.com/khawkins98/NewSheep/issues/324)/[#326](https://github.com/khawkins98/NewSheep/issues/326), pinned 2026-07-23), on the v02.27 ROM: an advanced diagnostic rig, not the
  supported 9.2.2 product arm (`newworld-native-product-v0228`). A profile-less
  `sheep boot` with `--env` or other custom inputs is refused rather than falling back to it
  ([#2939](https://github.com/khawkins98/NewSheep/issues/2939)); name `--profile heavy-finder` to select it. It **`INHERIT=`s `heavy-ata-aim-addbus`** and states only its
  delta (two gates set to their unset-equivalent values, explained in the file). The two PR [#326](https://github.com/khawkins98/NewSheep/issues/326)
  Finder fixes `NS_M18_OFCI_MACIO_ADDR` / `NS_M18_NK_MEM_CARVE` are **default-ON since [#338](https://github.com/khawkins98/NewSheep/issues/338)**, so
  this profile deliberately does *not* set them. Boot it with `sheep boot --profile heavy-finder`
  (which supplies the writable disk copy), or by hand with
  `--env 'NS_M18_ATA_IMAGE=/abs/path/to/a/copy.dsk'`. Walkthrough:
  `docs/newworld-boot/HEAVY-BOOT-GUIDE.md`.
- **`heavy-finder-v0227.profile`** / **`heavy-finder-v0224.profile`** — the ROM-family pair of
  `heavy-finder`, for any claim that must name its ROM. `…-v0227` runs the 9.0.1 ROM
  (NanoKernel v02.27) — the pairing every pre-2026-09 [#1151](https://github.com/khawkins98/NewSheep/issues/1151) finding was measured on, and one no
  user media produces. `…-v0224` (added 2026-09-04, [#1165](https://github.com/khawkins98/NewSheep/issues/1165)) runs `rom-newworld-921` (v02.24), the
  ROM the 9.2.1 boot medium's own System Folder carries, i.e. the MATCHED pair a real NewWorld Mac
  runs. Their resolved gate env is IDENTICAL (`--print-resolved`-verified), so a v0224-vs-v0227
  batch has one variable. `…-v0224` needs a `PREFS=` template because `ASSETS=` alone does not
  select the ROM. Both reached `[SYSV] osVersion=0x0921` + `[READY]` on the default disk with the
  guest VM off, measured 2026-09-04; a VM-ON v02.24 arm additionally needs the default-off
  `NS_M18_V0224_MMU_AUTH=1` (see `docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md`).
- **`heavy-finder-v0227-vmon.profile`** — **the v02.27 (Coherent Memory best-effort; Routed Memory retired in [#3509](https://github.com/khawkins98/NewSheep/issues/3509)/[#3510](https://github.com/khawkins98/NewSheep/issues/3510)) VM-on arm.** v02.27 is
  outside the [#3451](https://github.com/khawkins98/NewSheep/issues/3451) scope, so its default policy is hybrid and this profile names the explicit
  `NS_M18_GUEST_VM_OFF=0`. Exact-v02.28 product profiles (`newworld-native-product-v0228`,
  `newworld-e2e-v0228`) follow the guest's own setting by default since [#3451](https://github.com/khawkins98/NewSheep/issues/3451) and need no
  overlay. History: PR [#1206](https://github.com/khawkins98/NewSheep/issues/1206) made VM-**OFF** the NewWorld default (then a `StartVM` stub to
  `$B78`=0/noErr), so until this file landed **every** committed profile — `heavy-finder-v0227`
  included — silently booted VM-OFF, while 26 documents warned about that in prose. If you want
  this arm, boot it by name;
  do not hand-type the gates onto another profile. It sets `NS_M18_GUEST_VM_OFF=0` (until
  2026-11-27 also `NS_M18_VECTOR_LANE=0`, PR [#1287](https://github.com/khawkins98/NewSheep/issues/1287), which disabled the research
  vector-unavailable *synthesis*; [#2210](https://github.com/khawkins98/NewSheep/issues/2210) deleted that lane, so the variable is gone), and restates `ATA_IMAGE=` to the
  photoshop medium because **VM-on outcomes are medium-specific**.
  ⚠ Its expected result is a **PARK**, not Finder, so it deliberately clears the inherited
  `EXPECT=` and declares **`SCREEN_EXPECT=PARK_LIVE`** plus a measured `SCREEN_LIVE_RECT=`
  instead — see the next section.
- **`vde-reconnect.profile`** — pre-guest production-path transport probe used by
  `make test-vde-reconnect`. Its runner starts a private real `vde_switch`, requires a successful
  initial send, replaces that exact endpoint twice, crosses the reset hook, and requires generation-4
  recovery plus four-open/four-close teardown. This is host lifecycle evidence only; it does not
  claim that a guest authored or consumed the probe frame.
- **`newworld-e2e.profile`** — the required-pixels lifecycle gate used by
  `make e2e-newworld`. It inherits `heavy-finder`, selects a fixed 640x480/32-bit
  VNC prefs template, and asserts 9.2.1 System/`[READY]`, authentic Cuda
  POWERDOWN, and `[DUMP-DONE]`. The Python driver supplies the resolved ISO via
  `--media`, requires two non-blank stable Finder frames, signals the exact slot
  lease PID, and exports separate host/guest timings.
  It also validates `baselines/newworld-921.toml` and exports a path-free, full-SHA-256
  `baseline-manifest.json`; repeat batches hash the inputs once in the batch parent.
- **`newworld-product-base.profile`** — the shared shipping machine contract for managed
  Mac OS 9.2.x. It contains behavior-bearing settings, the sealed ROM plan's explicit admission
  selectors, and the exact Rage128Ps adapter choice. It deliberately excludes
  the slot harness's term-dump watchdog, ROM leniency, deprecated machine-selector alias, clock
  trace, PM4 trace, and per-run JIT diagnostic log. Focused acceptance profiles may inherit it,
  enable harness diagnostics, and add the observer they actually need.
- **`newworld-product.profile`** — SheepStation's compatibility launcher for existing NewWorld
  VMs. It inherits `newworld-product-base`, accepts caller-owned persistent prefs/media, and
  resets in-process on the same PID after authentic Cuda Restart (`#3360`, `#3507`; exit-75
  supervisor relaunch retired). It does not assert one guest OS version.
- **`newworld-native-product.profile`** — SheepStation's guided Mac OS 9.2.2 install/import
  launcher. It inherits the same product base and selects the native optical/ATA prefs template.
  Exact `1002:5046 / ATY,Rage128Ps` is the product default; guest-installed ATI software supplies
  the driver, while the persisted Default Display choice applies explicit `0` overlays.
- **`newworld-native-atapi-921.profile`** — bounded [#1151](https://github.com/khawkins98/NewSheep/issues/1151) fresh-install journey: pinned `iso-921`
  as read-only ATAPI master plus a caller-created ATA-slave target. Transport, Drive Setup, private
  media and ISO-free boot checks reuse the 9.2.2 native journey. Authenticated 9.2.1 installer UI
  states currently reach the functionally modal Agree/Disagree decision frontier; Agree delivery and
  all later states remain fail-closed until retained snapshots authenticate the guest transition and
  semantic controls.
- **`newworld-native-atapi-922-v0228.profile`** — the 9.2.2 ATAPI-master acceptance boot on the
  v02.28 ROM that universal 9.2.2 media carries ([#2503](https://github.com/khawkins98/NewSheep/issues/2503)). It asserts that ROM's cutover identity
  `ecc6f29a` and arms the read-only teardown VCB walk (`NS_M18_ATA_QUEUE_DUMP=1`) that prints
  `[ATAPI-ACCEPT] boot-vcb`; the v02.27 parent `newworld-native-atapi-922` unsets the only other
  switch for that line, so its own EXPECT cannot pass. The parent stays the native-install
  runner's default; `run_native_atapi_install.py --rom v02.28` selects this sibling and its prefs
  for both of that runner's non-packaged boots.
- **`newworld-e2e-v0224.profile`** — [#391](https://github.com/khawkins98/NewSheep/issues/391)'s exact v02.24 compatibility confirmation.
  It pairs the measured Mac OS ROM 8.4/v02.24 file with 9.2.1 media, derives the matching
  Trampoline from that ROM, and requires its family-specific cutover record before Finder.
- **`newworld-e2e-v0228.profile`** — [#391](https://github.com/khawkins98/NewSheep/issues/391)'s exact v02.28 compatibility confirmation.
  It pairs the measured universal 9.2.2 ROM and media, derives that ROM's larger Trampoline,
  and requires the v02.28 cutover plus Mac OS 9.2.2 SYSV evidence before Finder.
- **`newworld-e2e-idlewait-off.profile`** — [#397](https://github.com/khawkins98/NewSheep/issues/397)'s committed lifecycle control.
  It inherits `newworld-e2e` but selects `idlewait false`, proving the mandatory
  accounting service and authentic shutdown do not depend on host idle sleeping.
- **`oracle-86-cfm-watch.profile`** — the paravirtual Mac OS 8.6 HD reference boot (uses
  `PREFS=`, not the built-in NewWorld template).
- **`_template.profile`** — the annotated convention; copy it to start a new profile.

## Which media does my profile boot? (read this before diagnosing input or drivers)

The choice is deliberate and it changes guest behaviour, so it is worth knowing
before you spend boots on it.

| Profile | Boot volume | Why |
|---|---|---|
| bare `sheep boot` (no profile) → `newworld-native-product-v0228` | the pinned, read-only universal **Mac OS 9.2.2 installer** (`iso-922`) as native ATAPI optical media; its own v02.28 ROM | **The supported product path** ([#2503](https://github.com/khawkins98/NewSheep/issues/2503)), and still deterministic: a pinned, md5-recorded, read-only asset. |
| `heavy-finder` (advanced diagnostic rig; the bare default before 2026-10-17) | pinned, write-locked q314 9.2.1 **installed ATA** volume, copied per run; installer ISO attached as optical media | **Determinism.** Two agents on two machines get byte-identical substrate, which is what makes boots comparable and what [#381](https://github.com/khawkins98/NewSheep/issues/381)'s baseline discipline rests on. |
| `newworld-e2e*` | same pinned media, plus release acceptance | reproducible release gate |
| `newworld-product` / `newworld-native-product` | an **installed Mac OS 9.2.x** volume supplied by the caller | representativeness — exact Rage128Ps by default, using the guest-installed ATI software; callers can explicitly overlay Default Display |
| `newworld-ati-cursor-v0228` | caller-supplied installed 9.2.2 volume, booted with the v02.28 ROM that 9.2.2 media carries | **the exact Ps display regression bundle** ([#331](https://github.com/khawkins98/NewSheep/issues/331), [#681](https://github.com/khawkins98/NewSheep/issues/681)), driven by `make e2e-ati-video` ([#2503](https://github.com/khawkins98/NewSheep/issues/2503)) |
| `newworld-ati-cursor` | `newworld-native-product` plus cursor/motion acceptance instrumentation, on the 9.0.1/v02.27 ROM | the same bundle's v02.27 arm; parent of the ATI spike profiles |
| `newworld-ati-rage128ps-spike-v0228`, `newworld-ati-r100-spike-v0228`, `newworld-ati-cursor-adb-v0228` | caller-supplied installed 9.2.2 volume with the v02.28 ROM | the spike and ADB-control arms with only the ROM changed ([#2503](https://github.com/khawkins98/NewSheep/issues/2503)); each asserts `identity=ecc6f29a`. The parents keep v02.27, and `ss-rage128ps-game-census.py` still defaults to the v02.27 spike (`NS_RAGE128PS_PROFILE` selects the sibling) |

To boot an installed volume ad hoc: `sheep boot --system /path/to/system.dsk`
(also `--media`, `--target`).

**The trade-off has bitten before.** The default q314 boot volume performs one
USB device-descriptor pass and stops — `configured=0`, zero reports — while the
identical build on measured HFS+ installed volumes repeats enumeration and
delivers ~12k reports. The cause of that boot-volume difference remains open;
System Folder contents, ROM, System version alone, media type, device identity,
and bus speed have all been intervention-refuted in [#574](https://github.com/khawkins98/NewSheep/issues/574).

So: **if you are diagnosing something driver- or input-shaped and it looks dead,
check which volume booted before you suspect the code.** `SheepShaver/docs/DIAGNOSTICS.md`
carries the USB-specific evidence and its explicit unknowns.

For diagnostics, name the profile: the determinism of the pinned q314 volume is the point,
and the representativeness is one flag away when you want it. The bare `sheep boot` default
moved to the 9.2.2 installer on 2026-10-17 ([#2503](https://github.com/khawkins98/NewSheep/issues/2503)) because the first command a new developer
types should boot the supported product pairing; that medium is equally pinned and read-only.
A diagnostic that relied on the old implicit `heavy-finder` must now say `--profile heavy-finder`.
