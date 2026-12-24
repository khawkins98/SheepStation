# The boot PAIRING matrix — read before you write "X boots" or "X does not boot"

> **Status:** 🌿 iterating · **Created:** 2026-09-02 ([#1151](https://github.com/khawkins98/NewSheep/issues/1151)/[#1165](https://github.com/khawkins98/NewSheep/issues/1165)) · **Owner:** whoever last measured a cell.
> **One-line purpose:** a boot outcome on this rig is a property of a **PAIRING**, never of a single
> factor. This page is the standing rule plus the currently-measured cells.

---

## Product boot support

The supported NewWorld product path is **universal Mac OS 9.2.2 with the exact
`v02.28` ROM supplied by its selected boot media**, with Coherent Memory and guest
Virtual Memory following the Mac's own Memory control panel at 128/256/512 MiB
([#3451](https://github.com/khawkins98/NewSheep/issues/3451), 2026-11-28; 64 MiB keeps VM
off). This support policy was clarified on 2026-10-14 in
[#2451](https://github.com/khawkins98/NewSheep/issues/2451#issuecomment-6176432979).

| Boot path | ROM source | Support policy |
|---|---|---|
| Universal Mac OS 9.2.2 installer CD/ISO or supported installed ATA disk | Selected boot volume's exact admitted `v02.28` ROM, extracted automatically | **Supported default**; no separate ROM file required. Preserve the launcher's existing media/layout checks. |
| Mac OS 9.2.2 with a manual ROM override | Explicit, complete-identity validated ROM | Optional override remains available; a different OS/ROM pairing is **best effort**. |
| Mac OS 9.2.1 / `v02.24`, or `v02.27` diagnostic and custom pairings | Explicit admitted ROM or an available experimental media-selection path | **Best effort**; releases other than 9.2.2 are softly deprecated; ROM admission and a Finder witness do not establish product lifecycle support. |
| Bare/raw volumes, non-ATA or non-partition-6 automatic CLI disk layouts | May contain an extractable ROM | **Best effort / unqualified carrier**; existing automatic-launch refusals remain in place ([#2462](https://github.com/khawkins98/NewSheep/issues/2462)). |
| Other NewWorld systems, research ROMs, or guest VM-on outside the 9.2.2/v02.28/128–512 MiB Coherent scope (for example non-`v02.28` ROMs with explicit `NS_M18_GUEST_VM_OFF=0`) | Configuration-specific | **Best effort**; releases other than 9.2.2 are softly deprecated; Routed Memory is retired ([#2871](https://github.com/khawkins98/NewSheep/issues/2871) Phase C), and research gates and pairing-specific limits still apply. |
| OldWorld systems | User-supplied appropriate ROM | Existing compatibility path retained, **softly deprecated / best effort**; media-derived NewWorld ROM selection does not replace the supplied ROM. |

“Supported” identifies the product target, not a claim that every application,
graphics operation or lifecycle journey passes. The earlier 9.2.2 golden
[Console drawing failure](https://github.com/khawkins98/NewSheep/issues/2403) was
fixed on the supported path by [#2514](https://github.com/khawkins98/NewSheep/pull/2514)
(closed 2026-10-18), and the [guest shutdown tracker](https://github.com/khawkins98/NewSheep/issues/2082)
closed won't-fix on 2026-10-22 after [#2347](https://github.com/khawkins98/NewSheep/pull/2347)
fixed the harness race (leaving only a hang on the softly deprecated `v02.27` VM-on
Photoshop arm). Manual overrides do not bypass identity validation or qualify
another pairing.

The historical measured cells below retain their original outcomes and bounds;
they are diagnostic evidence, not additional supported product configurations.
See [the exact ROM identity list](SUPPORTED-ROMS.md) and
[the launcher source/layout rules](../../SheepShaver/tools/README.md).

## Soft deprecation policy

**Mac OS 9.2.2 is the product target. All other Classic Mac OS releases are softly deprecated.**
NewSheep prioritizes thin, fast emulation on Apple Silicon, substantial guest execution
optimizations, and ATI graphics for that target. The supported setup remains universal 9.2.2
with the selected boot media's exact v02.28 ROM, Coherent Memory and guest-controlled Virtual
Memory. Outside that scope (64 MiB, non-`v02.28` NewWorld ROMs, New Classic, OldWorld) NewSheep
declines a guest VM request by default (the hybrid policy), and guest VM-on outside exact
`v02.28` / 128–512 MiB Coherent Memory is best-effort research (Routed Memory was retired in [#2871](https://github.com/khawkins98/NewSheep/issues/2871)
Phase C).

Soft deprecation means:

- Existing OldWorld and other NewWorld compatibility paths remain available; no removal date is set.
- New setup guidance, product defaults, feature development, performance work and release
  acceptance center on Mac OS 9.2.2. Other releases are not equal product targets.
- Compatibility fixes for other releases may be accepted when bounded and useful to the shared
  substrate, but extending their ROM/OS coverage or qualifying their lifecycle is not a release
  prerequisite. Existing safety and correctness gates still apply to code we retain.
- Older-ROM/media diagnostic fixtures may remain pinned where they answer a 9.2.2 engineering
  question. Their use does not promote the fixture's OS release to product support.

In the developer tools ([#2503](https://github.com/khawkins98/NewSheep/issues/2503)): a bare `sheep boot` (and `make boot`) boots the universal 9.2.2
installer with its own v02.28 ROM, `make e2e` is the 9.2.2 lifecycle, and `sheep profiles` groups
recipes as supported 9.2.2, product launcher bases, or advanced/research by their pinned ROM.
Advanced paths are reached by naming them: `--profile heavy-finder`, `make e2e-oldworld`.

The established OldWorld path is expected to remain useful. Other NewWorld ROMs may work with
compatible media, but complete-identity admission and pairing-specific limits still apply; this
policy does not claim that most ROMs have been tested or admit arbitrary ROMs. Historical
measurements below keep their original arms and outcomes.

## 1. THE RULE

**A boot result names a PAIRING or it names nothing.** The factors that have each, on their own,
been shown to flip a boot from Finder to a wall on this rig are:

| Axis | Values seen to matter |
|---|---|
| **ROM family** | `v02.24` / `v02.27` / `v02.28` (+ the default-off `v02.13` / `v02.21` witnesses) |
| **Guest VM state** | No `[XLATE] VM-SHADOW DECLINED` = VM **off** (covers `state=hybrid` with `[VM-STATE] decision=declined` or a disk saved off, `state=switched-off` / `forced-zero`, and `state=guest-controlled` when VM is saved off in Mac OS) vs `[XLATE] VM-SHADOW DECLINED` = VM **on** (`policy=guest-controlled` when StartVM activates VM; `[NW-VM-SHADOW] INSTALLED` is retired and appears only in pre-[#3510](https://github.com/khawkins98/NewSheep/issues/3510) Routed logs) |
| **Boot medium** | which disk image, and whether it is the locked-per-run COW clone or something else |
| **Guest System version** | 9.0.4 / 9.1 / 9.2.1 / 9.2.2 — and whether it MATCHES the ROM |
| **Profile / launch path** | `sheep boot --profile …` vs `sheep --media …` vs a bare `ss-slot-boot.sh` |

So the smallest honest claim has the shape:

> "**\<ROM family\> + \<medium\> + VM \<on|off\>** reached \<landmark\> in \<N\> seconds, \<k\>/\<n\> runs,
> identified from `rom_md5` in `<RUNDIR>/launch`."

and the smallest honest negative adds its own bound:

> "… did **not** reach `[READY]` **within \<N\> s**." Never "never".

### Checklist before you write a boot claim

1. **Did you vary one axis, or did you change a profile?** A profile change can move the ROM,
   the medium, the prefs and the gate set at once — including through `INHERIT=` from a parent
   you did not edit (§4).
2. **Did you read `rom_md5` out of `<RUNDIR>/launch`, or did you trust the label?** Trust the
   record. Profiles have been re-pointed under their own names.
3. **Is there a control cell?** "v02.24 fails here" means nothing until v02.27 has been run on
   the *same* medium and VM state.
4. **Is the failure OURS?** An `abort()`, a refusal, an allowlist, a `[S2B-ASSET-*]` line and a
   guest System Error are five different things. §3 is the worked example of the difference.
5. **Are your instruments alive in the lane you are measuring?** Check which execution lane ran
   (`legacy-jit` stays active for normal Coherent Memory VM-off and VM-on execution; `decode-cache`
   runs uncached/aperture fetches or `NS_USE_JIT=0`; `interp` runs nested `execute_depth > 1`;
   `ijit` runs only under `NS_GUEST_INSTRUCTION_A64=1`, or in pre-`#3510` Routed VM-on logs after
   the retired `[NW-VM-SHADOW] INSTALLED` publish where most `ppc-cpu.cpp` observers stopped
   reporting and their **zero is a non-measurement**) — see
   [`../../SheepShaver/docs/DIAGNOSTICS.md`](../../SheepShaver/docs/DIAGNOSTICS.md)
   "⛔ `[PROGRESS hwm]` measures which lane is running" and run
   `python3 SheepShaver/tools/diagnostics/lane-visibility-audit.py`.

### Why this page exists

On 2026-09-02 a lane flipped `heavy-finder.profile`'s default ROM to `v02.24`, boots then aborted
with `[GUEST-DATA-MMU] FATAL`, and the result was written up — and filed as issue **[#1165](https://github.com/khawkins98/NewSheep/issues/1165)** — as
"**the v02.24 ROM does not boot**". That is false: v02.24 reaches a settled Finder desktop. The
abort is a **VM-on-only** consequence of *our own* ROM allowlist. Cost: at least three lanes lost
time, and one lane's entire measurement window turned out to be the ~11 s before an abort rather
than the park it believed it was measuring.

The same shape had already been recorded once: the park disk `target-921-classic-hfs.dsk` reaches
Finder in **no** configuration — either ROM family, either VM state — while the default disk
reaches it on both ROM families. Reporting either the ROM or the disk alone would have been wrong
both times.

---

## 2. CURRENTLY MEASURED CELLS

⚠ **Provenance.** These cells were measured by other lanes on their own branches; the two source
documents are not (yet) on `main`. Read them at the commits named before citing a number, and
re-measure rather than inherit a cell you need to be certain about.

- **8-cell matrix** — `docs/newworld-boot/I1165-V0224-BOOT-MATRIX.md`,
  branch `agent/1151-v0224boot`, commit `934dee1b8` (base `da9da88ec`).
- **Known-good recipe + receipts** — `docs/newworld-boot/FINDER-BASELINE-RECIPE.md`,
  branch `agent/1151-finderbaseline`, commit `dea56034c` (base `da9da88ec`).

ROM `v02.24` = md5 `f97d4382…`; ROM `v02.27` = md5 `66210b4f…`; ROM `v02.28` = md5
`d69b40cf8fe0fa00c98c75dd41e888d4`, header `ecc6f29a` (`Mac OS ROM 9.2.2 Universal.rom`, asset
`rom-newworld-922`) — all three read back out of `[S2B-ROM-ADMITTED]`, never from the profile label.
"default disk" = asset `disk-ata-921` (`q314-bootable-ata-locked-20260723.dsk`, locked, per-run
COW clone). "park disk" = `/Users/Shared/macemu/target-921-classic-hfs.dsk` (COW clone).
**"photoshop disk"** = `/Users/Shared/macemu/photoshop701-clean-benchmark-v2.dsk` (2 GiB, 9.2.x
System + Photoshop 7.0.1). ⚠ Always boot an APFS reflink clone — `cp -c <src> <clone>` — and pass
it with `NS_M18_ATA_IMAGE=<clone>`; never boot the source. Added to this page 2026-09-11 ([#1300](https://github.com/khawkins98/NewSheep/issues/1300));
before that this page contained **no** `v02.28` row and **no** mention of this medium at all.

| ROM | Medium | Guest VM | Outcome | Source |
|---|---|---|---|---|
| v02.24 | default | off | **FINDER** — `[SYSV] 0x0921`, `[READY] frontApp='Finder'`, 2/2 runs; **reproduced 2026-09-04 by the named profile `heavy-finder-v0224`** (`family=v02.24 header=ed26a1ef`, `rom_md5=f97d4382…`, `[READY]` @ 13.9 s, `EXC-NK] FATAL`=0, EXPECT 2/2 PASS) | matrix M1/M6; recipe §3 (16.3 s); profile header |
| v02.27 | default | off | **FINDER** — `[READY]`, incl. VNC-pixel-confirmed; **matched control re-run 2026-09-04 in the same batch as the v02.24 row above** via `heavy-finder-v0227` (`family=v02.27 header=ec86128e`, `[READY]` @ 11.6 s, FATAL=0) | matrix M7; recipe §1 (13.8 s) |
| v02.27 | 9.2.1 ISO wrapped as locked ATA (`make e2e-newworld`) | off | **FINDER** + authentic Cuda POWERDOWN, x2 | recipe §2 |
| v02.24 | park | **on** | **ABORT (OURS)** — `[GUEST-DATA-MMU] FATAL`, ~17 s; BootDrive `$210` had already flipped `0008→8023` at t≈14 s | matrix M2 |
| v02.24 | park | **on**, `NS_M18_V0224_MMU_AUTH=1` | **NO ABORT — PARK.** Ran the full 150 s (`TIMED_OUT=1`), `hwm=18958`, no `[SYSV]`/`[READY]`; i.e. the same wall as the v02.27 control beside it. The abort was our ROM allowlist; the gate admits a measured v02.24 handler row. 2/2 | [`I1165-V0224-MMU-AUTHORIZATION.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md) §4 |
| v02.24 | park | **on**, gate **off** (same binary as the row above) | **ABORT** — reproduces `pc=000abcf8 op=b4df0020 ea=3f91c000 status=1 reject=1` verbatim, `EXIT=134`. The intervention control for the row above: one variable. | same doc §4 |
| v02.24 | park | **on**, `NS_GUEST_DATA_MMU=0` | **ABORT** — byte-identical; the knob does nothing (§3) | matrix M4 |
| v02.27 | park | **on** | **PARK** — ran the full 147 s, `$210` stuck at `0x0008`, no `[SYSV]`, no abort. This is the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) wall. | matrix M5 |
| v02.27 | park | **on** | **PARK**, re-measured 2026-09-04 as the matched control for the two v02.24 rows above: full 150 s, `hwm=18949`, no `[SYSV]`/`[READY]` | [`I1165-V0224-MMU-AUTHORIZATION.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md) §4 |
| v02.24 | park | off (`NS_M18_CLASSIC_VM_DISABLE`) | host SIGSEGV @ 23.1 s — **confounded**, that patch is documented to break NewWorld Systems | matrix M3 |
| v02.27 | park | off (`NS_M18_CLASSIC_VM_DISABLE`) | host SIGSEGV @ 31.0 s — same confound | matrix M8 |
| v02.27 | park, **guest-authored VM-off clone** (`fable-e-vm-pair/target-921-vmoff-guestwritten-20260903.dsk`) | **off by the guest's own `'vm  '` 0 record** | `[NW-VM-SHADOW]` **0**, BootDrive flips, `read=3375`, then **host SIGSEGV @ ~10 s (OURS), 2/2** | `I1151-VM-MEDIUM-SEPARATION.md` §5 |
| v02.27 | park, **guest-authored VM-on clone** (`…/target-921-vmon-guestwritten-20260903.dsk`) | **on by the guest's own `'vm  '` 0 record** | **PARK** — shadow 2, `$210` stuck `0008` for 148 s, `read=792`, no abort. Same medium lineage as the row above. | same doc |
| v02.27 | park, **guest-authored VM-off clone** | **off by the guest's own `'vm  '` 0 record** | **host SIGSEGV, 3/3 reproduced 2026-09-04** — NK `sc` dispatcher `0x00f1aca4`, selector `0x1f`, recovered jump-table words `0x16161616` / `0x5574696c` (ASCII `"Util"`). ⛔ **Not repairable by moving the staged image**: `rom_virt` moved 240 MB leaves the live NK at `0x00f03000`/`0x00f10000` (ledger `1151-NK-IMAGE-RELOCATABLE`) | [`I1151-PARK-MEDIUM-CONTROL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-PARK-MEDIUM-CONTROL.md) §2–§3 |
| v02.27 | park, **guest-authored VM-off clone** | off (guest `'vm  '`) **+ `NS_GUEST_DATA_MMU=1`** | wall moves `PROGRESS hwm` ~41.3k → **~54.8k**, 3/3 — but the host SIGSEGV class survives; adding `NS_M18_NK_IMAGE_BANK=1` gives **1 clean / 2 SIGSEGV on the same command line** | same doc §4 |
| v02.27 | park, **guest-authored VM-off clone** | off (guest `'vm  '`) + `NS_GUEST_DATA_MMU=1 NS_M18_NK_IMAGE_BANK=1`, 300 s | **host SIGSEGV**, `hwm=54,822`, no `[SYSV]`/`[READY]` — **PAIR arm A** | same doc §5 |
| v02.27 | park, **guest-authored VM-on clone** | on (guest `'vm  '`) + `NS_GUEST_DATA_MMU=1 NS_M18_NK_IMAGE_BANK=1`, 300 s | **PARK**, `[NW-VM-SHADOW] INSTALLED hash=b3206e7e`, `read=793`, no `[SYSV]`/`[READY]` — **PAIR arm B**, same binary/env/batch as arm A | same doc §5 |
| **v02.28** | **photoshop** | **on** | **GUEST BOMB** — `error type 226` dialog on the Welcome screen by ≤8 s, 3/3. Frames byte-identical across the whole window and across all three runs, md5 `1a71bd00887b0638925393e9b6370518` (`armB-t60.png`, `armC-t8/11/14/17/21/26.png`, `armG-t20/60.png`). ⚠ `[NW-VM-SHADOW] INSTALLED` count = **0** — this arm bombs *before* the shadow publishes. Host log carries **zero** error text. | [#1299](https://github.com/khawkins98/NewSheep/issues/1299) (`3a339770e`); logs `20260911-000127.788`, `20260910-233451.71250`, `20260910-234003.77402` in [`i1298-evidence-20260911/`](#reproducers-for-the-photoshop-medium-rows); **+1 reproduced 2026-09-11 one-axis** (`i1300-evidence-20260911/t1a-v0228-*`) |
| **v02.27** | **photoshop** | **on** | **PARK** — silent, at the Welcome screen; frames byte-identical from first capture to timeout, md5 `fbf78b72e8dfaebad1ffd4605d595db0` (`armE-t20/40/70/110.png`, `armF-t25/80/140.png`), 2/2. `[NW-VM-SHADOW] INSTALLED` = **2** (`hash=dba3a1f4 ea=00378000 pa=0037c000`), `[PROGRESS hwm]` 19084 / 19663. No `[SYSV]`, no `[READY]`, no abort. | [#1299](https://github.com/khawkins98/NewSheep/issues/1299); logs `20260910-235139.88599`, `20260910-235725.96039` (+ reproduced 2026-09-11 one-axis on a different profile lineage, same shadow `hash=dba3a1f4`, `i1300-evidence-20260911/t1b-v0227-*`) |
| **v02.28** | **photoshop** | **off** (pre-[#3451](https://github.com/khawkins98/NewSheep/issues/3451) default `NS_M18_GUEST_VM_OFF`, `[VM-OFF] StartVM stubbed at payload +0x6b8c`) | **FINDER** — `[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=1185` @ **19.8 s**, VNC-pixel-confirmed, still a settled desktop 4 min later (`armA-finder.png` / `armA-late.png` differ only in the menu-bar clock rect `(514,5,522,14)`) | [#1299](https://github.com/khawkins98/NewSheep/issues/1299); log `20260910-232928.63042` |
| **the medium's own System-Folder ROM** (not one of ours), on **QEMU mac99** | **photoshop** | **on** | **FINDER, settled** (`qemu-oracle-finder.png`, `[$0B78]` state 3) — the first Finder-reaching VM-on cell anywhere in this campaign. ⚠ **ORACLE, SCOUT ONLY, NOT A JUDGE**: `../planning/newsheep/ORACLE-STRATEGY.md:18` rates QEMU **UNRELIABLE** at the CFM/NameRegistry/driver-load/mount altitude and `:40` says the gate wins on disagreement. It licenses "a VM-on Finder is reachable on this medium", nothing about *our* arms' mechanism. | [#1299](https://github.com/khawkins98/NewSheep/issues/1299) |

<a id="the-canonical-vm-on-arm"></a>

### THE CANONICAL VM-ON ARM — current Coherent arm and historical [#1300](https://github.com/khawkins98/NewSheep/issues/1300) record

**Current supported Coherent VM-on arm (`v02.28`, since [#3381](https://github.com/khawkins98/NewSheep/issues/3381) / [#3451](https://github.com/khawkins98/NewSheep/issues/3451)):** on exact `v02.28` with
Coherent Memory (`128/256/512 MiB`), `NS_M18_GUEST_VM_OFF` unset already selects `guest-controlled`
(`StartVM` unmodified; pass `--env NS_M18_GUEST_VM_OFF=1` for a VM-off `hybrid` control):

```sh
CLONE=<scratch>/ps.dsk; cp -c /Users/Shared/macemu/photoshop701-clean-benchmark-v2.dsk "$CLONE"
./SheepShaver/tools/sheep boot --profile newworld-native-product-v0228 --system "$CLONE"
```

Run `make -C SheepShaver e2e-newworld-coherent-vmon` to exercise the Memory control panel and
Restart lifecycle, or `make -C SheepShaver e2e-newworld-photoshop` to exercise Photoshop 7.0.1
on `v02.28` Coherent VM-on. Both targets use native NVRAM by default. See the
[Photoshop runner contract](../../SheepShaver/e2e/README.md#photoshop-coherent-vm-on)
for the medium and witnesses.

**Historical `#1300` `v02.27` research arm (`I1300-FE06-SELECTOR-REACH.md`,
`I1300-V0228-PAGE-COORD-DIVERGENCE.md`):** those Sept-2026 `#1300` measurements ran `heavy-finder-v0227`
under the now-retired Routed Memory architecture (`#3509`/`#3510`) and carried a deleted `#2210`
vector-lane opt-out. Do **not** copy that deleted flag — `#2210` removed the `#1225`/`#1287`
vector-unavailable synthesis lane, so the flag is ignored and `v02.27` no longer aborts at 2.4 s on
`[VECTOR-UNAVAILABLE]`. On current `origin/main`, `heavy-finder-v0227` runs Coherent Memory
best-effort and needs only `NS_M18_GUEST_VM_OFF=0`:

- **Profile:** `heavy-finder-v0227` · **ROM family:** v02.27 · **Timeout:** 150 s
- **Disk:** `/Users/Shared/macemu/photoshop701-clean-benchmark-v2.dsk` — **APFS reflink clone per
  boot** (`cp -c`); never boot the source.
- **Full env string:** `NS_M18_GUEST_VM_OFF=0` (Routed Memory is retired; Coherent Memory is the
  only NewWorld memory architecture)
- **Prefs:** the built-in slot prefs **plus one `vncserver true` line** (`heavy-finder-v0227`
  carries no `vncserver` key, so without it there is no frame to capture — and a guest bomb emits
  zero host-log text, so a frame is the only bomb-vs-park discriminator).

```sh
CLONE=<scratch>/ps.dsk; cp -c /Users/Shared/macemu/photoshop701-clean-benchmark-v2.dsk "$CLONE"
cd SheepShaver/tools && ./ss-slot-boot.sh --profile heavy-finder-v0227 --prefs <v0227-vnc.prefs> \
  --timeout 150 --label <l> --slot <N> --setenv NS_M18_ATA_IMAGE="$CLONE" \
  --env 'NS_M18_GUEST_VM_OFF=0'
```

Add instruments with further `--setenv` flags, e.g.
`--setenv 'NS_M18_PAGED_READ=0x0cf0:1;0x002687c0:37'` (⚠ the length after `:` is **decimal words**,
`atoi()`-parsed — `:0x94` silently reads ONE word).

<a id="reproducers-for-the-photoshop-medium-rows"></a>

**Reproducers for the photoshop-medium arms.** Preserved `#1299` frames and logs:
`/Users/Shared/macemu/dumps/i1298-evidence-20260911/`. Clone first, every time:

```sh
CLONE=<scratch>/ps.dsk; cp -c /Users/Shared/macemu/photoshop701-clean-benchmark-v2.dsk "$CLONE"

# v02.28 arms (VM-on is the #3451 default when NS_M18_GUEST_VM_OFF is unset; pass =1 for VM-off hybrid)
cd SheepShaver && ./tools/sheep boot --profile newworld-e2e-v0228 --timeout 90 --label <l> \
  --env NS_M18_ATA_IMAGE="$CLONE" \
  -- --slot <N> -- --mousebus adb --noclipboard true

# v02.27 arm (runs Coherent Memory best-effort today; #1299 ran pre-#3509 Routed + pre-#2210 vector opt-out)
cd SheepShaver/tools && ./ss-slot-boot.sh --profile heavy-finder-v0227 --prefs <PREFS> \
  --timeout 150 --label <l> --slot <N> --setenv NS_M18_ATA_IMAGE="$CLONE" \
  --env 'NS_M18_GUEST_VM_OFF=0'
```

⚠ **Traps (updated for `#3451` and `#2210`), all verified; violating them misconfigures or blinds the run.**
(1) **`NS_M18_GUEST_VM_OFF` is scoped by `#3451` (not globally default-on).** Inside Coherent VM-on's
scope (`v02.28`, Coherent/XLATE, 128/256/512 MiB), leaving `NS_M18_GUEST_VM_OFF` unset defaults to
**`guest-controlled`** (`[VM-STATE] policy=guest-controlled`), so a disk asking for VM runs VM-on;
to force the VM-off control there, pass `NS_M18_GUEST_VM_OFF=1` (`[VM-STATE] policy=hybrid`).
Outside that scope (`v02.27`, 64 MiB), leaving it unset defaults to **`hybrid`** (`[VM-STATE]
policy=hybrid source=default(out-of-scope: ...)`), which declines an ON request via `StartVM`'s
`vmOffErr` exit (`[VM-STATE] decision=declined`), so `v02.27` still requires `NS_M18_GUEST_VM_OFF=0`
for VM-on. (The `[VM-OFF] StartVM stubbed at payload +0x6b8c` giveaway belongs only to historical
pre-`#1897` `#1198` forced-zero logs.)
(2) **The old `#1300` `v02.27` vector-lane gate was deleted in `#2210`.** The research
vector-unavailable synthesis lane that used to abort `v02.27` at 2.4 s (`[VECTOR-UNAVAILABLE]
pc=500f0f48`) no longer exists, so no vector-lane flag is needed or read today (historical
pre-`#2210` `#1300` logs carried it).
(3) **A guest bomb emits ZERO host-log error text.** `grep`ping for SysError / FATAL / SIGSEGV
cannot tell a bomb from a park — only a display capture can. (`226` as a bare grep also
false-fires on `ticks=2264`.) Use `SheepShaver/tools/core/ss-visual-capture.py`.
(4) `<PREFS>` for the v02.27 arm is the built-in slot prefs **plus one `vncserver true` line** —
`heavy-finder-v0227` has no `vncserver` key, so without it there is no frame to capture.

### What these cells license

- **The ROM is not the discriminator on the default disk.** Both families reach Finder there.
  ⚠ **EXTENDED, 2026-09-11 ([#1300](https://github.com/khawkins98/NewSheep/issues/1300)) — this sentence is SCOPED to the default disk and does not
  generalise.** On the **photoshop** medium the ROM family **IS** a discriminator, VM-on: v02.28
  **bombs** (`error type 226`) where v02.27 **parks silently**, same disk lineage, same VM state
  (pre-`#2453` historical baseline; `v02.28` gained page coordination in `#2453` and Coherent VM-on
  in `#3381`).
  The original sentence stands exactly as written for the default disk; it was never a claim about
  every medium, and it is now known not to be one. Mechanism: below, and
  [`I1300-V0228-PAGE-COORD-DIVERGENCE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1300-V0228-PAGE-COORD-DIVERGENCE.md).
- **The medium is the discriminator.** 0 of 5 park-disk cells reached Finder, on either family
  and either VM state.
  ⚠ **STILL TRUE, AND NOW SHARPER ([#1300](https://github.com/khawkins98/NewSheep/issues/1300)).** The photoshop medium adds a third medium and does not
  contradict this: it is the medium that decides whether Finder is reachable *at all* (photoshop
  reaches it, park never does). But "the medium is the discriminator" must not be read as "the ROM
  never is" — **on a given medium, both axes can discriminate, and on photoshop both did** in the
  pre-`#2453` baseline: the medium decided Finder-reachability, the ROM decided *which* VM-on
  failure you got.
- **Historical `#1151`/`#1300` status, now superseded on `v02.28` Coherent Memory.** In the Sept 2026
  Routed-era matrix above, no cell was both Finder-reaching and VM-on on our side, while the **QEMU
  mac99 oracle row** proved **a VM-on Finder is reachable on the `photoshop` medium** (scout
  evidence, ORACLE-STRATEGY `:18`/`:40`). **Current status:** `exact v02.28 × Coherent Memory ×
  128/256/512 MiB` now reaches a settled Finder (`[READY]`) and authentic `CUDA POWERDOWN` (`exit=0`,
  `[XLATE] VM-SHADOW DECLINED`) with guest VM **on** on both `photoshop701-clean-benchmark-v2.dsk`
  (`#3381` 128/256/512 MiB cold boots and `#3360` 9/9 same-PID Restart generations) and installed
  universal 9.2.2 disks (`#3422`, `make e2e-newworld-coherent-vmon`), and guest-controlled VM is
  default-ON there since `#3451`. The earlier `v02.27` and pre-`#2453` `v02.28` rows remain valid
  historical measurements of those older configurations.
- **On the park disk, v02.24 gets STRICTLY FURTHER than v02.27 before failing** — it flips
  BootDrive and is inside live guest paging where v02.27 never flips it in 147 s. Our allowlist
  (§3) is what stands between v02.24 and whatever is past the wall.
  ⚠ **Partly answered, 2026-09-04 ([#1165](https://github.com/khawkins98/NewSheep/issues/1165)).** The allowlist is no longer what stands between them:
  with `NS_M18_V0224_MMU_AUTH=1` the v02.24 VM-ON arm no longer aborts and runs the full 150 s.
  **What is past the wall turns out to be the wall** — it lands on the same park as its v02.27
  control (`hwm` 18958 vs 18949, no `[SYSV]` in either). So the "strictly further" observation was
  about where each arm STOPPED, not about how far each could go. See
  [`I1165-V0224-MMU-AUTHORIZATION.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md).

### Blind edges carried from the sources

Timings were measured with 3–6 concurrent agents holding slots — treat the ordering as measured
and the seconds as indicative. Two lanes disagree on the v02.27+park+VM-off arm (one SIGSEGV at
31 s with dev-ata at 10.28 M reads; another reported no `[SYSV]` at 420 s with dev-ata frozen at
4,240 commands); not reconciled. Every "did not reach" is bounded by that arm's own timeout.

---

## 3. WORKED EXAMPLE — an abort that reads like a VM defect and is a ROM policy

```
[GUEST-DATA-MMU] FATAL pc=000abcf8 op=b4df0020 ea=3f91c000 width=2 msr=... status=1 reject=1
                 hasResult=0 hasPlan=0 txnStatus=0 txnReject=0 txnFault=0
```

> ⚠ **UPDATED 2026-09-04 ([#1165](https://github.com/khawkins98/NewSheep/issues/1165)).** This abort is now **avoidable**: `guest_dsi_live_route_authorized()`
> is no longer a bare family key but the presence of a **measured per-family handler row**, and a
> v02.24 row exists behind the default-off gate `NS_M18_V0224_MMU_AUTH`. With the gate unset
> everything below still describes the behaviour exactly. See
> [`I1165-V0224-MMU-AUTHORIZATION.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1165-V0224-MMU-AUTHORIZATION.md) for what the allowlist was
> actually protecting (two hard-coded handler PAs) and the measured v02.24 addresses.

**Decode the trailing fields before theorising about the address.** From
`SheepShaver/src/kpx_cpu/guest_dsi_live.h`:

| Field | Value | Meaning |
|---|---|---|
| `status=1` | `GuestDsiLiveOutcomeStatus::PreflightRejected` | the route declined *before* doing anything |
| `reject=1` | `GuestDsiLiveRejectCause::UnsupportedRuntime` | …because the ROM family is not authorized |
| `hasResult=0` `hasPlan=0` | — | **the MMU never walked the address.** `0x3f91c000` was never translated; it is not evidence about that EA at all |

The gate is `guest_dsi_live_route_authorized()` in
`SheepShaver/src/kpx_cpu/guest_dsi_live.cpp`, literally
`RomCompatIsV0227() || RomCompatIsV0228() || <opcode-test lease>`. The route it guards is only
reached once the VM shadow has published, so **a VM-off boot never reaches it** — which is
exactly why "v02.24 boots" and "v02.24 aborts" are both true and neither is a claim about the ROM.
`ppc-execute.cpp` takes an unconditional `abort()` on the rejected outcome rather than degrading,
so the abort is **ours**, not the guest's.

**`NS_GUEST_DATA_MMU=0` does not avoid it (measured, matrix M4 — byte-identical abort).** That
env var is read only by `guest_dsi_live_route_enabled()`, which in
`ppc_data_needs_canonical_dr1()` gates *only* the lexical opcode-test lease. Production arming is
`NsPpcCanonicalDataAuthority()` (`SheepShaver/src/include/ppc_memory_realm.h`) =
`shadow_published || NsPpcIsArenaInstruction(...)`, which never consults the env var. Anyone
planning to "turn the route off" on v02.24 should stop.

---

## 4. THE PROFILE-INHERITANCE FOOTGUN

`newworld-e2e.profile` does `INHERIT=heavy-finder`. When `heavy-finder` gained an `ASSETS=` line
during the same v02.24 flip, `newworld-e2e` **silently inherited it** while its own `PREFS=` still
pinned a different ROM. `make e2e-newworld` then failed with

```
INCONCLUSIVE: baseline identity asset(s) are not declared by resolved profile
'newworld-e2e': rom-newworld, trampoline-elf      (exit 4)
```

which reads like a harness bug and is a profile-inheritance consequence. Intervention-proven both
ways by the lane that hit it.

**Changing a parent profile's `ASSETS=` or `PREFS=` silently reconfigures every child.** Before
and after any such edit, run

```sh
SheepShaver/tools/ss-slot-boot.sh --print-resolved --profile <child>
```

**Two profiles now make the ROM axis nameable instead of hand-assembled.** `heavy-finder-v0224`
(added 2026-09-04, [#1165](https://github.com/khawkins98/NewSheep/issues/1165)) and `heavy-finder-v0227` are `--print-resolved`-identical apart from
`label`, `prefs` and `assets`, so a ROM-family comparison varies one axis by construction and each
run's `rom_md5` still has to be read back out of `<RUNDIR>/launch`. ⚠ `ASSETS=` alone does NOT
select the ROM — `sheep boot` sets `NS_SLOT_ROM` only from the asset named literally
`rom-newworld`, so a v02.24 profile needs a `PREFS=` template; a profile that overrode only
`ASSETS=` was measured still admitting `family=v02.27`.

on every child and diff the `assets=` / `prefs=` / `rom` lines. See
[`../../SheepShaver/tools/boot-profiles/README.md`](../../SheepShaver/tools/boot-profiles/README.md)
`INHERIT=`.

---

## 5. RELATED PAGES

- [`SUPPORTED-ROMS.md`](SUPPORTED-ROMS.md) — which exact ROM containers are admitted, and the
  ROM×System pairing asymmetry the baseline carries.
- [`HEAVY-BOOT-GUIDE.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/HEAVY-BOOT-GUIDE.md) — how to boot the HEAVY path at all.
- [`../../SheepShaver/tools/README-slots.md`](../../SheepShaver/tools/README-slots.md) — the slot
  protocol; never kill by name, never `--all` mid-wave.
- [`../../SheepShaver/docs/DIAGNOSTICS.md`](../../SheepShaver/docs/DIAGNOSTICS.md) — lane
  visibility: which instruments are blind after the VM publish.

## Open / unconfirmed

- `v02.28` Coherent VM-on now reaches Finder and shuts down authentically at 128/256/512 MiB on
  both `photoshop` and installed universal 9.2.2 disks (`#3381`, `#3360`, `#3422`, `#3451`).
  On 9.2.1 media, the VM axis is separable on the volume (`System Preferences` rsrc `'vm  '` 0,
  `I1151-VM-MEDIUM-SEPARATION.md`), and the "default" Finder disk can never be VM-on because its
  installer-CD System has no `ptch` 420 at all.
- The park disk's failure mechanism is unnamed; it is the [#1151](https://github.com/khawkins98/NewSheep/issues/1151) frontier.
- The two conflicting v02.27+park+VM-off observations above are unreconciled.
- ⚠ **There is still NO healthy VM-off control on the park medium.** The 2026-09-04 pair rows
  above are the closest anyone has got: same binary, env, batch and medium lineage, but arm A ends
  in OUR host fault, so the pair licenses nothing about VM. *"Does the wall survive VM-off?"* is
  **UNANSWERED on this medium** — see [`I1151-PARK-MEDIUM-CONTROL.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/archive/2026-11/newworld-boot/I1151-PARK-MEDIUM-CONTROL.md)
  §5–§6 and ledger row `1151-VMOFF-CONTROL-EXISTS`.

## 2026-10-12 v02.28 page-coordination repair candidate

The historical v02.28/Photoshop/VM-on error226 row above describes main before
its recipe existed; it remains valid historical evidence. Candidate `bc406c672`
adds the independently measured recipe. On exact universal9.2.2 ROM
(SHA256 `1cddc81677f7cfff75cc6a341452e62e83cc26bdadb3b9a81118689a5499e085`)
x guest-controlled VM on x private canonical Photoshop-v2 Speedometer derivative,
256MiB/JIT on/ATI off/arena route1/ExtFS disconnected, one changed-candidate run
verified VM shadow publication, actionable Finder, Speedometer Open and CPU
"The tests are done!". **Full workload FAIL:** paired CPU clock interval7.980s
is below the unchanged10s qualifier. No qualified iterations, exports, Quit or
authentic shutdown in that first attempt. A separately registered four-repetition
workload later passed its clock guard but refused the nonempty report filename.
With the bounded W-adapted filename helper, one successor now passes the full
functional workload: CPU warmup+3, four actual Replace confirmations and positive
partition2 exports, all unchanged clock qualifiers, Quit to stable Finder and
authentic shutdown/exit0. All3926 source/638 extra pins matched, owners/private
media are gone. This is the same named v02.28/JIT1/ATI0 arm; timing remains
unqualified. No general v02.28 VM, v02.27 cause, ATI, installer or performance claim.
Exact flags, candidate identity, historical custody defect and artifacts are in the
[recipe result](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/V0228-PAGE-COORD-RECIPE.md). Subsequently,
[#2871](https://github.com/khawkins98/NewSheep/issues/2871) / [#3381](https://github.com/khawkins98/NewSheep/pull/3381)
promoted `v02.28` Coherent VM-on (128/256/512 MiB) to default, [#3451](https://github.com/khawkins98/NewSheep/issues/3451)
enabled guest-controlled VM by default in that scope, and [#3510](https://github.com/khawkins98/NewSheep/pull/3510)
retired Routed Mach-VM shadow publication.
