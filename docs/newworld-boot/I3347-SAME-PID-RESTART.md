# Same-process Restart and the StartInit stack

[Issue #3347](https://github.com/khawkins98/NewSheep/issues/3347) originally tracked the explicit
`NS_NEWWORLD_RESTART=1` diagnostic. Under [Issue #3360](https://github.com/khawkins98/NewSheep/issues/3360)
Stage 3, same-process NewWorld Restart is now the sole Restart path for NewWorld profiles
(`[RESTART-POLICY] mode=same-pid source=default`), and `NS_NEWWORLD_RESTART` plus the legacy
`#460` exit-75 supervisor relaunch path have been retired. See the [packaged lifecycle
check](../../SheepShaver/e2e/README.md#packaged-siliconsheep-legacy-combined-disk-lifecycle).

The measurements here used installed universal Mac OS 9.2.2, exact ROM v02.28,
`newworld-native-product-v0228`, Coherent Memory, guest VM off, 256 MiB, normal JIT, and stock WP3.
Each boot used a new, distinct-inode writable clone of the retained disk with SHA-256
`d8ee850c922ad576835ed04a66d40b5d10f8f05b1818d61981eb4a70dd2dab75`. The slot lease bound the
loaded binary and both boot generations to one process. The guest itself requested RESET via
Finder's Special menu. The retained source verified before and after every run.

## BootGlobs supplies the first divergent operand

**VERIFIED in the paired traces.** Both generations reached the first `stwu r4,-4(r1)` at
`680613f4` with `EA=000025fc`. The following occurrence of that instruction pushed the same
continuation `5000011e` at the same 68k PC `5000064c`. The stack pointer changed.

| Boot generation, PID 72333 | Original r1 | Original DAR | Retry r19 | Retry DAR |
| --- | --- | --- | --- | --- |
| Cold | `00180000` | `0017fffc` | `00180000` | `0017fffc` |
| Warm | `902e0000` | `902dfffc` | `902e0000` | `902dfffc` |

The original DSI entered `00f132c0`. The `stw r21,-4(r19)` retry at `00f15eb8` repeated the
address and reached the nested handler `00f135a0`. The debugger's saved frame recorded
`SRR0=00f15eb8 DAR=902dfffc DSISR=42000000`. MemRetry preserved the original operand in this
observed chain. This run reached cold Finder READY and warm ECB publication. It missed a second
SYSV and READY over the registered 100-second warm window.
[Operand trace](https://github.com/khawkins98/NewSheep/issues/3347#issuecomment-7190951619)

In a separate run, PID 82694 joined the BootGlobs word to the original fault:

| Exact instruction boundary | Cold | Warm |
| --- | --- | --- |
| `680efeb0`, `lwz r4,0(r22)` | address `0fa22fe4` | address `0fa22fe4` |
| `680efeb4`, load result | r4 `00000000` | r4 `7c000775` |
| `680649f4`, `add r1,r4,r1` | `00000000 + 00180000` | `7c000775 + 00180000` |
| `680649f8`, add result | r1 `00180000` | r1 `7c180775` |
| `680613f4`, original store | DAR `0017fffc` | DAR `7c180771` |

The reset boundary read `7c000775` from the BootGlobs bank field before Trampoline. The warm
debugger saved DAR `7c180771` and DSISR `42000000` at `SRR0=00f15df4`. That instruction
is `stb r23,-4(r19)` in the retained v02.28 ROM, consistent with the unaligned original store.
The debugger frame joins the address for this run. The aligned run above directly measured the
retry's live operands.

Cold [`InitAll()`](../../SheepShaver/src/main.cpp) authors the four BootGlobs words. The
same-process [reset path](../../SheepShaver/src/Unix/main_unix.cpp) on the measured base omits that
writer. StartInit reads the old bank field and incorporates it into the bootstrap stack. The retained
QEMU v02.28 early-boot ladder has no paired operand observations at these sites, so the earliest
global oracle divergence remains unmeasured.
[Producer trace](https://github.com/khawkins98/NewSheep/issues/3347#issuecomment-7191031311)

## Frame restoration advances the boot

**VERIFIED, limited to the measured intermediate milestones.** Local candidate `b99a8eae2` on
`2c63ff4f6` calls the same BootGlobs writer before warm re-entry. PID 89488 read back the
restored address `0fa22fe4`, MemTop `0fa23000`, bank base `00000000`, size `10000000`,
and bank-table sentinel `ffffffff`. It republished the ECB and reached the warm AF0
initialization transition `0000 → ffff`. The prior timeout sampled warm AF0 at zero.
The candidate then returned to the debugger region with a different register tuple. It still
missed the second SYSV and READY in the registered 100-second window. Authentic warm
Power Down remains unmeasured.
[Candidate result](https://github.com/khawkins98/NewSheep/issues/3347#issuecomment-7191140480)

A second run on the same loaded candidate binary added the timed RAM observer. PID 69624 reached
both SYSV and Finder READY markers across authentic Restart, BootGlobs restoration, rebind and
the second ECB publication. The subsequent guest-facing shutdown request sampled `AF0=0000`.
The guest returned to the debugger region during shutdown and never acknowledged Cuda Power Down
within the 65-second shutdown wait. Monitor cleanup ended that run by host SIGTERM.

| Candidate run | Second SYSV and Finder READY | Authentic warm Power Down | Debugger-loop sample |
| --- | --- | --- | --- |
| 89488, plain | Missed in 100-second post-reset window | Unmeasured | `r24=00f27534 r10=6806ab2c` |
| 69624, timed RAM observer | Reached in the same PID | Acknowledgment absent in the 65-second shutdown wait | `r24=00f27534 r10=680614d4` |

The timed observer produced its capped 16 MiB of physical RAM. The published KDP was at
`0fdfe000`, outside that range. The probe therefore gives opcode readback and no new saved
exception frame. The recorded arena bytes match the retained decompressed v02.28 ROM at the two
sampled candidate addresses. `6806ab2c` is `lswx r3,0,r16`, and `680614d4` is
`stw r4,0(r18)`. The snapshot came from PID 69624 after its shutdown request. An instruction
decode and a sampled r10 value cannot authenticate the original fault where it occurred.

Six further runs of the four-word candidate (`87b046fb6`, four plain and two with the timed
observer armed and no capture due) all stopped before the second READY. Seven of the eight
live runs of that candidate stopped there, and none completed a shutdown.
[Repeat results](https://github.com/khawkins98/NewSheep/issues/3347#issuecomment-7194772686)

## A stale `.EDisk` size word builds a phantom RAM disk

**VERIFIED on diagnostic branch `diag/3347-debugger-frame`** (local, on the candidate
`b99a8eae2`, read-only observers, `NS_M18_REACH` armed so the JIT fast path was off).

The warm debugger's save record under the published KDP `0fdfe000` read
`SRR0=00f15d34 SRR1=00005010 DAR=70000400 DSISR=40000000` in three agreeing samples (PID 69593):
a load miss in MemRetry on behalf of arena PC `6806ab2c`. That PC and the `6806ac1c` sampled in
one other run are both inside the ROM's native BlockMove copy.

The last dispatch at the BlockMove entry before the stop (PID 11725) was `_BlockMoveData` with
`A0=70000400`, `A1=013091e0`, `D0=00000200` and continuation `A5=500b625a`. `500b625c` is the
`A22E` in the ROM `.EDisk` driver's Prime: a 512-byte read of block 2 of a drive based at
`70000000`.

The `.EDisk` Open at `500b60c6` loads `a2=[$DDC]`, a base from `[a2-0x4a]` and a size from
`[a2-0x46]`, and installs a drive when the size is nonzero. `[$DDC]` is BootGlobs. Sampled at
that Open in both generations (PID 16540):

| Generation | `[$DDC]` | base `[-0x4a]` | size `[-0x46]` | end after the add |
| --- | --- | --- | --- | --- |
| Cold | `0fa22fe4` | `70000000` | `00000000` | `70000000`, no drive |
| Warm | `0fa22fe4` | `70000000` | `bb61ffec` | `2b61ffec`, drive installed |

Cold `InitAll()` never writes the size word. It is zero on a cold launch only because guest RAM
is fresh. In PID 16540 the warm boot reached Finder, Finder's Special > Shut Down landed, and
the guest entered the debugger with `SRR0=00f15eb8 DAR=70000000 DSISR=42000000`, a store to
the same drive. The pre-READY stop and the Shut Down stop therefore share this cause. The
writer of the base `70000000` was not traced.
[Measurements](https://github.com/khawkins98/NewSheep/issues/3347#issuecomment-7196041130)

## Clearing the frame completes the lifecycle

**VERIFIED, n=3, plain build.** [#3353](https://github.com/khawkins98/NewSheep/pull/3353) at
`2749fbac2` zeroes `[BootGlobs-0x100, MemTop)` and then runs the four-word writer, on the
restart path only. With no observer, PIDs 25073, 26681 and 28343 each reached both Finder READY
markers across one authentic RESET and rebind, read back `edisk_size=00000000` before rebind,
shut down from Finder's Special menu on the first selection with no host Power-key request,
and ended with authentic CUDA POWERDOWN, exit 0 and clean DSErr.
[Acceptance result](https://github.com/khawkins98/NewSheep/issues/3347#issuecomment-7196150410)

The change merged as `8e8bef9f0`. On that commit one supported-path cold boot without the
restart option (PID 57531) reached Finder and powered down from the Special menu with exit 0,
and one same-process lifecycle (PID 64955) passed again, at host load1 near 10.

These were three runs on one arm with one Restart per process. They give no rate and say
nothing about guest VM on or other ROMs. The 0x100 window was a bound: only the two `.EDisk`
words were measured consumers.

## The window clear was replaced by a whole-RAM reset

[#3358](https://github.com/khawkins98/NewSheep/pull/3358) (`cff91a217`, closing
[#3355](https://github.com/khawkins98/NewSheep/issues/3355)) removed
`ClearBootGlobsFrameForRestart()`. The restart path now zeroes all of guest RAM, re-runs the
cold low-memory and BootGlobs initialisation, and prints
`[RESTART] guest RAM cleared size=... xlm_sig=... xlm_irq=...` before the BootGlobs readback.
That PR records two Restarts in one process on two installed media and one Restart from the
optical installer, and traces the `.EDisk` base `70000000` to a ROM write at `50007a7c`. Its
description owns those results.

An independent check on `cff91a217` with the [#3347](https://github.com/khawkins98/NewSheep/issues/3347) menu-only runner: one supported-path cold
boot (PID 83691) and one same-process lifecycle (PID 85741) each ended with authentic CUDA
POWERDOWN, exit 0 and clean DSErr, and the lifecycle printed the new witness line with
`edisk_size=00000000`. One run each, installed 9.2.2 on v02.28 with guest VM off.

Stage 6 remains tracked in [#3343](https://github.com/khawkins98/NewSheep/issues/3343).

## Stage 1 qualification receipts ([#3360](https://github.com/khawkins98/NewSheep/issues/3360))

[Issue #3360](https://github.com/khawkins98/NewSheep/issues/3360) extended same-process Restart
qualification beyond the single-generation VM-off baseline above. **(Historical Stage 1 state:
during Stage 1, `NS_NEWWORLD_RESTART` was opt-in (default OFF) pending Stage 2/3; `#3507` in Stage 3
subsequently retired `NS_NEWWORLD_RESTART` and `#460` exit-75 relaunch altogether.)**

- **Item 1 — Coherent VM-on across memory sizes (VERIFIED, 9/9 generations):** Installed Mac OS
  9.2.2 with guest VM on (`photoshop701-clean-benchmark-v2.dsk`, v02.28, Coherent Memory) passed 3
  consecutive same-PID generations each at 128 MiB, 256 MiB, and 512 MiB with authentic `CUDA
  POWERDOWN` and clean `AF0-LIVE`.
  [VM-on results](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7229634453)
- **Item 3 — Native NVRAM in-process reset (VERIFIED):**
  [#3411](https://github.com/khawkins98/NewSheep/pull/3411) (`cf065f7a1`) added
  `DurableFlash::reopen_firmware_from_checkpoint()` and `ns_nvram::native_wire_reset_for_restart()`
  so `NS_NVRAM_NATIVE_WIRE=1` reopens firmware phase from the active bank checkpoint in-process
  across same-PID Restart without leaving stale generation state.
  [NVRAM results](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7230641177)
- **Item 2 — Installer, Startup Disk switch, and ATAPI guest-eject persistence (VERIFIED):**
  - [#3414](https://github.com/khawkins98/NewSheep/pull/3414) (`4295efc88`) derives
    `/chosen/bootpath` from the native NVRAM `common` partition `boot-device` across same-PID
    Restart (2/2 live runs: ATAPI CD to ATA slave `@1:6` PID 62293, and grafted partition p6 to p7
    `@0:7` PID 63400).
    [OFCI results](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7231897704)
  - [#3419](https://github.com/khawkins98/NewSheep/pull/3419) (`fcddc4163`) preserves a guest-ejected
    ATAPI tray (`present=0`, `sense=2/3a/00`, `blocks_read=0` in Gen 1, PID 5235) across same-PID
    Restart while still clearing `ata.atapi.guest_ejects` per generation.
    [ATAPI eject results](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7236125727)
  - Full fresh-install same-PID Restart on `b2d7db77c` (`NS_NEWWORLD_RESTART=1`,
    `NS_NVRAM_NATIVE_WIRE=1`, single process PID 33386): booted `macos-922-uni.iso`, completed a
    clean Mac OS 9.2.2 install onto a fresh 2 GiB ATA slave disk (`Macintosh HD`, `@1:6`), switched
    `Startup Disk` to `Macintosh HD`, restarted in-process into the freshly installed 9.2.2 desktop
    via `[OF-BOOTDEV]`, dismissed Setup Assistant, and completed authentic `CUDA POWERDOWN` (`rc=0`,
    clean `AF0-LIVE`, `JIT-FASTPATH LIVE`).
    [Fresh-install results](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7236618859)
- **Item 4 — `v02.28` 5-gen host-resource soak, `v02.27` multi-ROM check, and SiliconSheep opt-in
  surface (VERIFIED):**
  - [#3424](https://github.com/khawkins98/NewSheep/pull/3424) and
    [#3427](https://github.com/khawkins98/NewSheep/pull/3427) (`b9812a1ce`) admitted explicit opt-in
    `NS_NEWWORLD_RESTART=1` on native-NVRAM Macs in SiliconSheep and advance `run_id` cleanly on
    same-PID Restart without tearing down the Console noVNC session (preserving default exit-75
    relaunch until Stage 3's `#3505` retired relaunch).
  - [#3435](https://github.com/khawkins98/NewSheep/pull/3435) (`bd84f1fa9`) preserved the 5
    process-level PM4 callback/selector groups across `AtiRage128ProbeReset()` (fixing unpainted
    post-Restart Finder menu bars / `[ATI-2D] reject reason=gui op=94`).
  - `v02.28` 5-generation host-resource soak on `bd84f1fa9` (`newworld-native-product-v0228`,
    Coherent Memory, 256 MiB, VM off, single process PID 16831, `ss-slot-boot.sh --clone-ata`
    `ata_clone_source_file_id=16777233:54591585`): 6/6 authenticated Desktop generations (cold Gen
    0 + 5 consecutive Finder `Special -> Restart`s -> `CUDA POWERDOWN`, `rc=0`, clean `AF0-LIVE`,
    `JIT-FASTPATH` `state=LIVE`, `0` `HLE-GUEST-SPAN` refusals, `0` `[ATI-2D] reject reason=gui
    op=94`, full painted Finder menu bar + advancing live clock in `gen0..5.png`, authenticated
    `uidump` Finder foreground JSON per generation). Host resources showed zero FD leak (`57`
    across all 6 generations), zero thread leak (`17-18`), and bounded RSS after Gen 1's whole-RAM
    zeroing (`550.78 -> 536.45 MiB` across Gens 1-5).
  - `v02.27` multi-ROM check on `bd84f1fa9` (`newworld-native-product`, `[S2B-ROM-ADMITTED]
    family=v02.27`, Routed Memory per `rom=other` scope, single process PID 77726): 3/3
    authenticated Desktop generations (cold Gen 0 + 2 consecutive Finder `Special -> Restart`s ->
    `CUDA POWERDOWN`, `rc=0`, clean `AF0-LIVE`, `JIT-FASTPATH` `state=LIVE`, `0` `HLE-GUEST-SPAN`
    refusals, `0` `[ATI-2D] reject reason=gui op=94`; FDs `57 -> 57 -> 57`, threads
    `18 -> 18 -> 18`, RSS `642.59 -> 644.12 MiB` across Gens 1-2).
    [Pre-registration](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7238661612)
  - Live `run_nvram.py --backend sheep --restart-mode same-pid` qualification on `27ffa9759`
    (`--stages health green black wire-off`, using [#3431](https://github.com/khawkins98/NewSheep/pull/3431)
    and [#3435](https://github.com/khawkins98/NewSheep/pull/3435)): **PASS (`4/4` stages,
    `NVRAM-LANE: PASS stages=4`)**. `health` passed (`system_alert` `clear`), `green` and `black`
    proved all 5 same-PID Restart proofs (`guest_reset`, `in_process_unwind`, `same_boot_log`,
    `same_pid_live`, `post_reset_ready`) + retained native NVRAM owner lock + color persistence
    across both same-PID Restart and relaunch, and `wire-off` proved color revert under same-PID
    Restart when native NVRAM wire is off (`NS_NEWWORLD_RESTART` was opt-in / default OFF at Stage 1,
    since retired in `#3507`).
    [Pre-registration](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7239033006)
  - Live `run_nvram.py --restart-mode same-pid` remaining `sheep` stages and `SiliconSheep`
    (`--backend app`) qualification on `ed030bef9`:
    - `--backend sheep --restart-mode same-pid --stages health crash one-bank both-banks`:
      **PASS (`4/4` stages, `NVRAM-LANE: PASS stages=4`)**.
    - `--backend app --restart-mode same-pid --stages health green`: **PASS (`2/2` stages,
      `NVRAM-LANE: PASS stages=2`)**, verifying `AppRun.restart()` (`score_same_pid_gen0` /
      `score_same_pid_shutdown`, `system_alert` `clear` under `NS_NM_TRACE=1` slow-path
      `JIT-FASTPATH state=OFF`), all 5 same-PID Restart proofs `true`, `ATI-2D-REJECTS total=0`,
      and `store_witness` across both same-PID Restart and relaunch inside `SiliconSheep`
      (`NS_NEWWORLD_RESTART` was opt-in / default OFF at Stage 1; the `nvram_reset_lane.py:184-188`
      `--restart-mode` forwarding fix landed in `#3443` below).
    [Pre-registration](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7239276673)

  - Live `run_nvram.py --backend sheep --restart-mode same-pid --stages reset` on `13680ec7a`
    (post-[#3443](https://github.com/khawkins98/NewSheep/pull/3443) `nvram_reset_lane.py`
    `--restart-mode` forwarding fix): **PASS (`NVRAM-LANE: PASS stages=1`, `app/reset exit=0`)**
    across both `persisted-green` (all 5 same-PID proofs `true`, `restart` `PERSISTED`
    `ccccffff6666`, `[RESTART] machine reset/rebind complete`, `ATI-2D-REJECTS generation=2
    total=0`) and `clean-preferences` (`system_alert` `clear`, `ATI-2D-REJECTS total=0`), closing
    Stage 1 qualification 100%.
    [Pre-registration](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7240412818)
    / [Results](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7240617964)

## Stage 2 default-ON promotion ([#3360](https://github.com/khawkins98/NewSheep/issues/3360))

> *Historical Stage 2 policy — superseded in Stage 3 by `#3507`.*

- **Stage 2 policy (superseded by `#3507`):** Before `#3507` removed
  `ns_newworld_restart_decide()`, `NS_NEWWORLD_RESTART`, and `#460` exit-75 relaunch, Stage 2
  defaulted `NS_NEWWORLD_RESTART` ON (`mode=same-pid source=default`) for finalized NewWorld Coherent
  Memory exact-`v02.28` profiles (VM-off and Coherent VM-on), kept `NS_NEWWORLD_RESTART=0`
  (`mode=exit-75 source=opt-out`) as a temporary opt-out, kept `NS_NEWWORLD_RESTART=1`
  (`mode=same-pid source=env`) as explicit NewWorld opt-in, kept Routed / `rom=other` /
  `vm-on-fallback` / OldWorld on exit-75 (`source=scope`), and kept the standalone
  `bank_checkpoint_bound() && !native_wire_enabled()` exit-75 fail-safe intact. On `origin/main`
  post-`#3507`, NewWorld profiles run same-PID Restart unconditionally (`[RESTART-POLICY]
  mode=same-pid source=default`) and standalone bank-checkpoint without native wire fails closed
  with `exit(70)`.
- **3-arm live verification on `bff27733c` (`slot2`, `ns-boot-lock.sh shared`, private APFS clones
  of `macos922-import-source.dsk`):**
  - **Arm A (`newworld-native-product-v0228`, `NS_NEWWORLD_RESTART` unset):** `[RESTART-POLICY]
    mode=same-pid source=default`, Gen 0 `[READY]` -> Finder `Special -> Restart` -> `[RESTART]
    machine reset/rebind complete; host resources preserved` -> Gen 1 `[READY]` (same PID) ->
    Finder `Special -> Shut Down ` -> `CUDA POWERDOWN` (`EXIT=0`, `ATI-2D-REJECTS generation=2
    total=0`, clean `AF0-LIVE`).
  - **Arm B (`newworld-native-product-v0228`, `NS_NEWWORLD_RESTART=0`):** `[RESTART-POLICY]
    mode=exit-75 source=opt-out`, Gen 0 `[READY]` -> Finder `Special -> Restart` -> `[CUDA]
    authentic guest RESET acknowledged; exiting for relaunch ([#460](https://github.com/khawkins98/NewSheep/issues/460))` (`EXIT=75`).
  - **Arm C (`newworld-native-product`, `v02.27` `rom=other`, `NS_NEWWORLD_RESTART` unset):**
    `[ARCHITECTURE] architecture=routed source=scope rom=other`, `[RESTART-POLICY] mode=exit-75
    source=scope`, Gen 0 `[READY]` -> Finder `Special -> Restart` -> `[CUDA] authentic guest RESET
    acknowledged; exiting for relaunch ([#460](https://github.com/khawkins98/NewSheep/issues/460))` (`exit_status=75`).
  [Pre-registration](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7240618270)
- **Stage 2 default-ON soak & live verification of PR [#3461](https://github.com/khawkins98/NewSheep/issues/3461) on `7b9ed75dc` (`slot1`,
  `ns-boot-lock.sh shared`, binary SHA-256 `df3f5f87b0...`):**
  - **`run_newworld_virtual_memory.py --coherent-vmon-lifecycle --native-nvram off --slot 1`
    (omitting `--restart-mode`, `su_schedule=disabled-on-clone(sha=082771f156799c0c)`):**
    **PASS (`COHERENT-VMON: PASS restart=same-pid native_nvram=off`)** — Legs 1–3 ran in one PID
    under PR [#3461](https://github.com/khawkins98/NewSheep/issues/3461)'s dynamic default (`[RESTART-POLICY] mode=same-pid source=env`, VM-on `[READY]`
    `17.8s` -> Memory CP Off -> `[CUDA] RESET` -> `[RESTART] machine reset/rebind complete` ->
    VM-off `[READY]` `16.7s` -> Memory CP On -> `[CUDA] RESET` -> `[RESTART]` -> VM-on `[READY]`
    `19.9s` -> `[CUDA] POWERDOWN` `EXIT=0`, `[ATI-2D-REJECTS] generation=3 total=0`,
    `JIT-FASTPATH LIVE`), and Leg 4 confirmed fresh-process `VM Storage` persistence (`cnid=2785`,
    `278,921,216` bytes, `EXIT=0`, `[ATI-2D-REJECTS] generation=1 total=0`).
  - **3-generation `v02.28` `newworld-native-product-v0228` `iso-922` soak (`NS_NEWWORLD_RESTART`
    unset):** **PASS (`EXIT=0`)** — `[RESTART-POLICY] mode=same-pid source=default`, 3 `[READY]`
    generations (`12.4s`, `10.9s`, `10.3s`, clean `AF0-LIVE 0000->ffff->0000` each generation),
    2 authentic Finder `Special -> Restart` same-PID resets, `CUDA POWERDOWN`, `[ATI-2D-REJECTS]
    generation=3 total=0`, `JIT-FASTPATH LIVE`.
  - Stage 3 exit-75 retirement was subsequently completed across `#3502`, `#3505`, `#3507`, and `#3508`.
  [Pre-registration](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7244619102)
  / [Results](https://github.com/khawkins98/NewSheep/issues/3360#issuecomment-7244765383)

## Retained evidence

The raw receipts include exact loaded build identities, lease snapshots, preflight paths,
private-clone device/inode pairs, source hashes, and boot logs. These packets reside under
`/Users/Shared/macemu/dumps/` on the maintainer host.

| Packet | Source head | Observation |
| --- | --- | --- |
| `i3347-restart-operand.zOisuCIW` | `a851209c0`, base `60b52e00c` | Original and retry operand join |
| `i3347-restart-bootglobs.CdXg0RgX` | `d2bb2d7ff`, same base | Exact BootGlobs load and stack add |
| `i3347-restart-fix.Hrced8Tl` | `b99a8eae2`, base `2c63ff4f6` | BootGlobs readback and bounded warm timeout |
| `i3347-restart-successor.KqwVZlvW` | Same loaded build ID as the candidate | Second Finder READY, timed RAM and shutdown stall |
| `i3347-restart-menu.*` (4), `i3347-restart-menu-obs.*` (2) | `87b046fb6` | Six pre-READY stops, menu-only runner |
| `i3347-restart-frame.*` (7) | `diag/3347-debugger-frame` on `b99a8eae2` | Save record, failing BlockMove, `.EDisk` Open cells, trial clear |
| `i3347-restart-fix2.*` (3) | `2749fbac2` | Three plain full lifecycles and the branch-tip gate receipt |
| `merge-8e8bef9f0-cold.r0dYtSuv`, `merge-8e8bef9f0-restart.gjG7moH6` | `8e8bef9f0` (main) | Integration cold boot and one full lifecycle |
| `sanity-cff91a217-cold.KCR2bSg4`, `sanity-cff91a217-restart.LRfhzFlI` | `cff91a217` (main) | Cold boot and one full lifecycle after the whole-RAM reset |
| `i3360-vmon-samepid-restart-20261127/` | `ee3066006` (main, [#3406](https://github.com/khawkins98/NewSheep/issues/3406)) | Coherent VM-on 128/256/512 MiB x 3 gens same-PID (9/9 PASS) |
| `i3360-nvram-samepid-20261127/` | `4b391fec1` (merged `cf065f7a1`, [#3411](https://github.com/khawkins98/NewSheep/issues/3411)) | Native NVRAM in-process checkpoint reopen across same-PID Restart |
| `i3360-installer-probe-20261128/` | `cf065f7a1` (main, [#3411](https://github.com/khawkins98/NewSheep/issues/3411)) | Pre-fix installer Startup Disk NVRAM `boot-device` probe |
| `i3360-ofci-bootdev-20261128/` | `d6ad4e30a` (merged `4295efc88`, [#3414](https://github.com/khawkins98/NewSheep/issues/3414)) | OFCI `/chosen/bootpath` from NVRAM `boot-device` (2/2 PASS) |
| `i3360-atapi-eject-20261128/` | `51ea05513` (merged `fcddc4163`, [#3419](https://github.com/khawkins98/NewSheep/issues/3419)) | Guest ATAPI eject persisted across same-PID Restart (PID 5235) |
| `i3360-fresh-install-samepid-20261128/` | `b2d7db77c` (main) | Full fresh-install 9.2.2 same-PID Restart into new HD (PID 33386) |
| `i3360-ati-reset-pm4-20261128/` | `426412cb7` (merged `bd84f1fa9`, [#3435](https://github.com/khawkins98/NewSheep/issues/3435)) | `AtiRage128ProbeReset()` PM4 binding preservation live check (PID 6443) |
| `i3360-stage1-item4-soak-20261128/` | `bd84f1fa9` (main) | `v02.28` 5-gen host-resource soak (PID 16831) + `v02.27` 2-restart multi-ROM check (PID 77726) |
| `i3360-nvram-samepid-e2e-20261128/` | `27ffa9759` (main) | Live `run_nvram.py --backend sheep --restart-mode same-pid` (`health`/`green`/`black`/`wire-off`, 4/4 PASS) |
| `i3360-nvram-samepid-full-20261128/` | `ed030bef9` (main) | Live `run_nvram.py --restart-mode same-pid`: `sheep` (`health`/`crash`/`one-bank`/`both-banks`, 4/4 PASS) + `app` (`health`/`green`, 2/2 PASS) |
| `i3360-nvram-reset-samepid-20261128/` | `13680ec7a` (main, [#3443](https://github.com/khawkins98/NewSheep/issues/3443)) | Live `run_nvram.py --backend sheep --restart-mode same-pid --stages reset` (`app/reset`, `persisted-green` + `clean-preferences` PASS) |
| `i3360-stage2-default-on-20261128/` | `bff27733c` (`feat/3360-newworld-restart-default-on`) | Stage 2 default-ON 3-arm live check: Arm A unset (`same-pid` `EXIT=0`), Arm B `=0` (`opt-out` `EXIT=75`), Arm C `v02.27` (`scope` `EXIT=75`) |
| `i3360-stage2-soak-20261128/` | `7b9ed75dc` (main, post-[#3448](https://github.com/khawkins98/NewSheep/issues/3448)/[#3461](https://github.com/khawkins98/NewSheep/issues/3461)) | Stage 2 soak: `--coherent-vmon-lifecycle --native-nvram off` default `same-pid` (4/4 legs PASS) + 3-gen `v02.28` `iso-922` unset soak (`EXIT=0`, `ATI-2D-REJECTS=0`) |
