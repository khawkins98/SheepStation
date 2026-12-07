# The known-good Finder baseline (re-established 2026-09-02, IMPLEMENTER AJ)

Written because [#1151](https://github.com/khawkins98/NewSheep/issues/1151) work had been comparing a parked arm against a "healthy" arm without a
reproducible, receipted Finder boot to anchor either. This file is that anchor.

> ⛔ **HISTORICAL ANCHOR (`v02.27` / Mac OS 9.2.1, last verified on `3d9d98d69` on 2026-09-19;
> post-`#2210`/`#3509`/`#3510` update 2026-11-29):** Between 2026-09-10 (`fd47af7ca`, `#1225`) and
> 2026-09-19 §1's `heavy-finder-v0227` recipe SIGABRTed at ~1.4 s on `[VECTOR-UNAVAILABLE]
> unsupported=9 pc=500f0f48`, until PR `[#1715](https://github.com/khawkins98/NewSheep/issues/1715)` added `NS_M18_VECTOR_LANE=0` to
> `heavy-finder-v0227.profile` (giving `[READY] desktop settled frontApp='Finder'` at **85.3 s**,
> `BOOT-VERDICT: PASS` on `3d9d98d69`).
>
> **On `origin/main` (2026-11-29):** `#2210` subsequently deleted `NS_M18_VECTOR_LANE` (replacing
> that research lane with default-ON `NS_VEC_GATE` in `vec_unavailable_nk.h`) and removed
> `NS_M18_VECTOR_LANE=0` from `heavy-finder-v0227.profile`; the three pinned addresses stay in the
> interpreter (`#1249`), and `NS_M18_VECTOR_LANE` has no live runtime reader. In addition, `#3509`
> and `#3510` retired Routed Memory and `[NW-VM-SHADOW]`, so supported product Finder validation
> (including VM-off via `NS_M18_GUEST_VM_OFF=1`) runs on universal Mac OS 9.2.2 (`v02.28`) under
> Coherent Memory (`make -C SheepShaver e2e` / `newworld-e2e-v0228` / `newworld-native-product-v0228`),
> while `heavy-finder-v0227` stays a softly deprecated best-effort diagnostic baseline under Coherent
> Memory.
>
> **What the 2026-09-02..19 section below records:** §1–§6 preserve the historical `da9da88ec` /
> `3d9d98d69` measurements (where `NS_M18_VECTOR_LANE=0` was still needed before `#2210`); anyone
> re-measuring this `v02.27` rig on current `origin/main` must update this banner with the commit
> measured.

⛔ **Verdict scoped to 2026-09-02, where it belongs (2026-09-19).** As written this line said
*"the baseline is INTACT. **Nothing that booted a day ago has stopped booting.**"* in the present
tense, directly under the historical `2026-09-19` note recording that §1's recipe had temporarily
stopped booting on `fd47af7ca`. Both cannot be read as current. The historical 2026-09-02 verdict reads:

> **As of 2026-09-02, on base `da9da88ec`: the baseline is INTACT.** Nothing that booted a day
> ago has stopped booting. Four independent arms measured on that tree reached a settled Finder
> desktop, one of them pixel-confirmed. One thing did break and is named in section 4 — it is an
> *asset declaration* in the e2e profile, not the boot.

Everything below was measured on worktree `/private/tmp/ns1151-finderbaseline`, branch
`agent/1151-finderbaseline`, base `da9da88ec`, binary built there
(`SheepShaver/src/Unix/SheepShaver`, SDL3, JIT, VDE).

---

## 1. THE RECIPE

```bash
cd <worktree>/SheepShaver
make build
./tools/sheep boot --profile heavy-finder-v0227 --timeout 150 -- --clone-ata
```

Resolved pairing (read back from `<RUNDIR>/launch` and `<RUNDIR>/prefs`, never assumed):

| Component | Value |
|---|---|
| ROM | `/Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom` |
| `rom_md5` | `66210b4f71df8a580eb175f52b9d0f88` |
| ROM family | `[S2B-ROM-ADMITTED] family=v02.27 header=ec86128e` |
| Boot disk (ATA dev 0) | asset `disk-ata-921` -> `/Users/Shared/macemu/q314-bootable-ata-locked-20260723.dsk` (671219712 B), **per-run COW clone** |
| CD | asset `iso-921` -> `/Users/Shared/macemu/Apple Mac OS 9.2.1/macos_921_ppc.iso` |
| Trampoline | asset `trampoline-elf` -> `…/2001-12-19 - Mac OS ROM 9.0.1.rom.src/MacOS.elf` |
| Profile | `heavy-finder-v0227` (INHERIT `heavy-ata-aim-addbus`; `NS_M18_NW_DISK_AUTOMOUNT=1`, UNSET `NS_M18_ATA_ACCEPT`). PR `#1715` temporarily carried `NS_M18_VECTOR_LANE=0` until `#2210` deleted `NS_M18_VECTOR_LANE` and removed it from the profile. |
| Guest | Mac OS 9.2.1, VM **off** |

`--clone-ata` is mandatory: it gives the run a private copy-on-write disk so parallel agents
never share a writable image.

### Receipts (slot run `/tmp/ss-slots/slot0/runs/20260902-222927.94570`)

```
[SYSV] osVersion=0x0921 (9.2.1)
[BOOT] idle frontApp='Finder' modal=0 win=0x833ea0 title='Desktop' menubar=20 ticks=706 (11.8s)
[READY] desktop settled frontApp='Finder' menubar=20 modal=0 ticks=826 (13.8s)
BOOT-VERDICT: PASS   EXPECT: 2/2 present, 0 absent-violations
grep -c 'EXC-NK] FATAL' boot.log  ->  0
```

### Pixels

Add `--prefs <abs>/SheepShaver/tools/prefs-templates/newworld-e2e.prefs` (the built-in template
is `nogui true` with no VNC server, so the bare recipe genuinely cannot be pixel-scored). The
slot wrapper then assigns port `5900+SLOT`. Captured frame on slot 1
(`/tmp/ss-slots/slot1/runs/20260902-223335.8850`, saved `/tmp/aj-v0227-finder.png`): Mac OS 9
menu bar with the **Finder** application menu, the "Mac OS 9.2.1" volume window open on the
desktop, Trash, and the volume + Unix icons. That is a settled Finder desktop.

### Engine-blind corroboration (`NS_M18_BOOT_LADDER=1`, same run)

```
[BOOT-LADDER] t=13.025 sample=14 ... bootdrive=8023 defvcbptr=0017b1e0 app="Finder"
[BOOT-LADDER] SUMMARY armed=1 elapsed=148.378 samples=148 ... view=MEASURED app="Finder"
```

### Device corroboration (same run, atexit)

```
[ATA] reads=11033134 writes=22224 identify=5 read=2456 sec_rd=42411 bad_cmd=2 aborts=0 berr=0
      order=EC@1>91@2>20@3:PASS
[MMIO] dev-ata 0xf3020000+0x000200 reads=11033134 writes=22224
```

Scored only with `[SYSV]`, `[READY]`, the boot ladder's `app=`, the `dev_ata` counters, and VNC
pixels. **Not** with `[PROGRESS hwm]`, `[HB]`, `ticks_guest60`, or anything in the
`block_observers` family — those are hosted only at legacy-JIT block-entry sites and stop
accumulating at a VM publish, so they measure which lane runs, not progress.

---

## 2. THE SECOND, INDEPENDENT PATH: `make e2e-newworld`

`make e2e-newworld` (profile `newworld-e2e`, isolated config, outside the slot lease system)
also reaches Finder and shuts down cleanly:

```
EXPECT: 5/5 present, 0 absent-violations
BOOT-VERDICT: PASS
PASS: profile-matched Mac OS Finder pixels, main-thread mouse capture/release,
      authentic shutdown, and clean exit
```

The five EXPECT tokens include `[ROM-COMPAT-CUTOVER] COMMITTED … identity=ec86128e`,
`[SYSV] osVersion=0x0921`, `[READY] desktop settled`, `[CUDA] authentic guest POWERDOWN
acknowledged; Shutdown complete.`, `[DUMP-DONE]`.

### The two paths agree on the ROM and DISAGREE on the medium

| | slot path (`heavy-finder-v0227`) | e2e path (`newworld-e2e`) |
|---|---|---|
| ROM | 9.0.1, md5 `66210b4f…`, v02.27 | same |
| Trampoline | staged `MacOS.elf` | same |
| Boot medium | `q314-bootable-ata-locked-20260723.dsk` (671 MB crafted APM ATA), COW clone | the **9.2.1 ISO wrapped as a locked ATA disk** at launch (`sheep --media`: `macos_921_ppc.iso.ata.dsk`) |
| Prefs | built-in `nogui true`, no VNC | `newworld-e2e.prefs`: `screen win/640/480`, `vncserver true`, `nosound true`, `idlewait true` |
| Extra env | — | `NS_GUEST_CLOCK_TRACE=1` |
| Shutdown | none (SIGTERM at timeout) | driven guest POWERDOWN, asserted |

So **two different 9.2.1 media both reach Finder on v02.27.** The Finder-reaching property is
not unique to one crafted disk.

### One flake to expect

The first `e2e-newworld` attempt failed *after* `BOOT-VERDICT: PASS` on the lifecycle clock
qualification: `guest Ticks rate 63.236 Hz is outside 60.15+/-1.75 Hz`. The immediate repeat
passed. That gate is host-load sensitive and 3-6 other agents hold slots; a red there with a
green BOOT-VERDICT above it is a timing artifact, not a boot regression.

---

## 3. ROM x DISK PAIRINGS MEASURED HERE

Every arm identified by `rom_md5` in `<RUNDIR>/launch`.

| ROM | md5 / family | Disk | Result |
|---|---|---|---|
| 9.0.1 | `66210b4f…` / v02.27 | `q314-bootable-ata-locked` (COW) | **Finder**, `[READY]` 13.8s |
| 9.0.1 | `66210b4f…` / v02.27 | same, + VNC prefs + ladder | **Finder**, `[READY]` 15.9s, pixels |
| 9.0.1 | `66210b4f…` / v02.27 | 9.2.1 ISO-as-locked-ATA (e2e) | **Finder** + clean POWERDOWN, x2 |
| **v02.24** | `f97d4382…` / v02.24 | `q314-bootable-ata-locked` (COW) | **Finder**, `[READY]` 16.3s |
| 9.0.1 | `66210b4f…` / v02.27 | `target-921-classic-hfs.dsk` via `sheep --media` | INCONCLUSIVE — the emulator exited (EXIT=70) seconds after the CPU banner with `nocdrom = true`; the `--media` wrapper is not the same configuration as the recipe, so this measures the harness path, not the disk. The established matrix (`934dee1b8`) already reports that disk 0/5. |

**The v02.24 row is new information.** `heavy-finder`'s default-baseline flip (`dd1403cd5`) was
committed with a header saying "UNVERIFIED AT THE TIME OF THE FLIP". It is now verified for the
VM-off Finder boot: `sheep boot --profile heavy-finder --timeout 150 -- --clone-ata` reaches
`[SYSV] osVersion=0x0921` and `[READY] desktop settled frontApp='Finder'` at 16.3 s with
`[S2B-ROM-ADMITTED] family=v02.24 … ROM-file-md5=f97d43821fea307578697a64b1705f8b` and zero
`EXC-NK] FATAL`. Both ROM families reach Finder on this medium, matching the matrix run.

---

## 4. WHAT DID CHANGE

`dd1403cd5` ("tools: move the default baseline to NanoKernel v02.24") is an ancestor of this
base; its revert `352dbe913` is **not**. So this tree carries the flip.

The flip does not break the boot (section 3). It broke **`make e2e-newworld`**, because
`newworld-e2e.profile` does `INHERIT=heavy-finder` and therefore inherited
`ASSETS='rom-newworld-921 iso-921'`, while its own `PREFS=newworld-e2e.prefs` still pins
`rom @asset:rom-newworld@` (the 9.0.1 / v02.27 ROM). The declaration and the prefs disagreed:

```
INCONCLUSIVE: baseline evidence failed: baseline identity asset(s) are not declared by
resolved profile 'newworld-e2e': rom-newworld, trampoline-elf      (exit 4)
```

Intervention: restating `ASSETS='rom-newworld trampoline-elf iso-921'` on `newworld-e2e.profile`
(commit `88e6ed63d` on this branch) clears it, and the gate then runs and passes. A tree that
takes the upstream revert `352dbe913` instead does not need this line.

---

## 5. GATES ON THIS TREE

- `make test-jit` — `METRIC pass=420 fail=0 total=420 score=100`; Instruction-MMU `pass=45 fail=0 total=45 score=100`.
- `make -C src/machine check-portable` — built and `all 67 portable tests passed` (rc=0; rc=2 would be a build failure).
- `make e2e-setup` — `READY — boot and the e2e harness` (2 warnings: SiliconSheep `node_modules` absent, `finderdisk` not staged; neither is used by this recipe).

## 6. BLIND EDGES

- Bounded negatives only: the park disk was not re-measured in the recipe's own configuration
  here, only through `sheep --media`, which failed for a harness reason within seconds. Say
  "no Finder in N seconds", never "never".
- No VM-on arm was run. Every Finder arm above is VM-off and publishes no `[NW-VM-SHADOW]`.
- Timings are load-measured with 3-6 concurrent agents holding slots; treat the ordering as
  measured and the seconds as indicative.
- `tools/lane-visibility-audit.py` does not exist at this base, so the instrument choice in
  section 1 is justified from source (`ppc-cpu.cpp` boot-ladder hook, `dev_ata.cpp` counters),
  not from that audit.
