# Operation NewSheep — Assets & Tooling

> **Note (2026-08-04):** 1 commit hash cited below names pre-rewrite commits and no longer resolve. History was rewritten to strip AI-attribution trailers ([#491](https://github.com/khawkins98/NewSheep/issues/491)); content is byte-identical but every SHA changed. The hashes are kept as historical labels — prefer the `#NNN` issue and PR references. See [`docs/README.md`](../../README.md).

> **Status:** 🟡 Active · **Created:** 2026-06-14 · **Updated:** 2026-12-29
> **Why this doc exists:** Tracks the ROMs, disk images, ELFs, and tooling that Operation NewSheep depends on.
> _Markers: ✅ done · 🟡 in progress · ⏸ blocked/deferred · ☐ todo._

> The real dependencies the effort needs, and their current state. Update as items are sourced/installed.

**Start here: the supported path needs one user-supplied asset.** Universal Mac OS 9.2.2 install
media (logical asset `iso-922`; identity, verification and sources on
[`INSTALLER-MEDIA.md`](../../INSTALLER-MEDIA.md)) supplies its own v02.28 ROM. SiliconSheep and a
bare `SheepShaver/tools/sheep boot` read that ROM from the installer and need no ROM file. `make e2e`
uses the extracted ROM `rom-newworld-922` as a file, but since [#2535](https://github.com/khawkins98/NewSheep/issues/2535) the tools take it from
SiliconSheep's ROM cache or extract it from the same installer when no copy is staged
([`GETTING-STARTED.md` §3](../../GETTING-STARTED.md#3-make-e2e-and-the-golden-journey)), so the
user supplies only the installer. What each tier needs, including the toolchain and
[`Brewfile`](../../../Brewfile), is on [`GETTING-STARTED.md`](../../GETTING-STARTED.md).

Everything else on this page is for **advanced** work, following the
[soft-deprecation policy](../../newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy):
the v02.27 9.0.1 ROM and 9.2.1 media are the diagnostic/performance baseline, and ROM 1.1 with
the Mac OS 8.6 disk is the OldWorld path. `sheep doctor` reports what resolves. Paths under
`/Users/Shared/macemu/` and `~/Downloads/` below are the maintainer's machine; the
[maintainer machine inventory](#maintainer-machine-inventory-not-setup-guidance) collects the ones
that are not otherwise tied to a tool default.

## ROM-matched Trampoline asset: `MacOS.elf` (proprietary — NOT in the repo; do not commit)

The HEAVY/NewWorld boot loads `MacOS.elf`, the PowerPC Trampoline/NanoKernel image contained in
the configured Mac OS ROM. It is Apple's copyrighted ROM content and is never committed. [#391](https://github.com/khawkins98/NewSheep/issues/391)'s
normal path extracts the exact payload from the configured ROM at runtime. One closed manifest in
`SheepShaver/src/include/trampoline_loader.h` binds each admitted ROM checksum/file identity to its
exact payload size and FNV-1a-64; unknown ROMs and cross-family payloads refuse before guest launch.

- **Normal path:** configure one admitted ROM; no separately staged ELF is needed.
- **Optional explicit override:** `NS_M18_ASSET` may name a staged ELF for diagnostics, but its
  size and hash must match the active ROM's manifest or startup fails closed.
- **Backward-compatible default path:** `/tmp/newsheep/dump-9.0.1/MacOS.elf`. A matching file is
  accepted for v02.27; a stale or cross-family file is ignored in favor of extraction from the ROM.
- **Gates do not need the `/tmp` copy:** `tools/gates.sh` hands the machine suite the permanent
  source via `NS_M18_ASSET` (resolved and md5-checked by `sheep resolve --deep trampoline-elf`),
  and reports UNMEASURED, not FAIL, when it cannot be resolved ([#1608](https://github.com/khawkins98/NewSheep/issues/1608); CONTRIBUTING.md, "Build
  and gate selection").
- **Permanent source (NOT purged — re-stage from here):**
  `/Users/Shared/macemu/newworld-roms/2001-12-19 - Mac OS ROM 9.0.1.rom.src/MacOS.elf`
  (md5 matches; lives alongside the ROMs). The `.rom.src/` dir also holds `Bootscript`, `Parcels`, `Parcels.src`.
- **(Re)stage it** (one of):
  - `cp "/Users/Shared/macemu/newworld-roms/2001-12-19 - Mac OS ROM 9.0.1.rom.src/MacOS.elf" /tmp/newsheep/dump-9.0.1/MacOS.elf`
  - or, for a direct `ss-slot-boot.sh` launch, pass
    `--setenv "NS_M18_ASSET=/Users/Shared/macemu/newworld-roms/2001-12-19 - Mac OS ROM 9.0.1.rom.src/MacOS.elf"`.
    The path contains spaces, so `--env` would split it into invalid tokens. This selects the
    loader input; `--chrp-transition-elf` is a separate CHRP-custody identity argument.
- **How it's produced (extraction):** the `.rom.src/` components are the decompressed/extracted Mac OS ROM
  parcels (the ROM-dump tooling in `/tmp/newsheep/venv` produced the `dump-9.0.1/` staging from the ROM).
  The permanent `.rom.src/` copy is the source of truth — re-stage from it rather than re-extracting.

> **⚠️ Hard-won lesson (2026-06-20):** `/tmp` is purged by macOS, so the *default* staged copy vanishes.
> When it did, the boot **silently limped into a `0x20000000` crash** and cost a full day of mis-diagnosis
> (memory/CPU/code were all red herrings — it was a missing input file). The loader is now a **hard fatal**
> with a loud `[S2B-ASSET-MISSING]` banner (`trampoline_loader.cpp`, commit `2e538bdc`) instead of limping.
> **Durable fix landed:** runtime auto-extraction removes the manual staging requirement. The
> user supplies the admitted ROM; the emulator finds only that ROM's exact Trampoline payload.

## ATI Rage 128 Pro NDRV: `pr863-ATY-Rage128Ps-21008.pef` (proprietary — NOT in the repo; do not commit)

The Rage128Ps game/3D harness (`SheepShaver/tools/diagnostics/ss-rage128ps-game-census.py`) requires the **exact
stock** ATI display NDRV. `sheep doctor` reports this optional variation's inputs before launch. If
the NDRV is absent, the census reads its exact byte range from the configured games disk, verifies
the SHA-256, and atomically stages it. A present wrong file is never overwritten.

This PEF is a census/oracle input, **not a product prerequisite**. Managed Mac OS 9.2.2 VMs default
to exact Rage128Ps and use the ATI software already installed in the guest System Folder; users do
not extract or configure an NDRV to select the supported product adapter.

- **Identity:** `ATY,Rage128Ps` / `.Display_Rage128`, PEF (`Joy!peffpwpc`), 89,832 bytes,
  sha256 `6e87ea55617f5a5328b254ed5bc27a363e1511739f6acbcc0c5aa6b45059b4a7`.
- **Default permanent path (NOT purged):**
  `/Users/Shared/macemu/pr863-ATY-Rage128Ps-21008.pef`
  (`ss-rage128ps-game-census.py`, `DEFAULT_NDRV`/`NDRV_SHA256`). Override with `NS_RAGE128PS_NDRV`
  or `--ndrv`. `/private/tmp/pr863-ATY-Rage128Ps-21008.pef` is legacy only and is no longer the
  default.
- **Provenance / how to re-extract from media.** It is not a separate download: it lives inside the
  games disk image and is contiguous in the HFS allocation, so a raw carve reproduces it byte-exactly:
  ```bash
  dd if=/Users/Shared/macemu/macos922-ref-20261229.dsk \
     of=/Users/Shared/macemu/pr863-ATY-Rage128Ps-21008.pef bs=1 skip=162151296 count=89832
  shasum -a 256 /Users/Shared/macemu/pr863-ATY-Rage128Ps-21008.pef   # must equal the sha256 above
  ```
  Verify the hash before use; an unverified carve is rejected by the harness anyway.

> **⚠️ Same purge trap as `MacOS.elf` (hit 2026-08-14):** the only copy lived under `/private/tmp`,
> macOS purged it, and **no permanent path or provenance was recorded anywhere in the repo**. That
> blocked every Deus Ex quit-hang experiment until the file was recovered by scanning the games disk
> for the PEF magic and hashing each candidate. The permanent copy and the `dd` recipe above exist so
> a recurrence costs minutes rather than a session. [#990](https://github.com/khawkins98/NewSheep/issues/990) removed that purge dependency: the
> permanent path is now the default and a missing file is re-derived from owned media on demand.

## ATI game-census media (proprietary — NOT in the repo; do not commit)

These are all remaining media inputs resolved by `ss-rage128ps-game-census.py`. Normal doctor runs
check presence and size; `sheep doctor --deep` also hashes the measured default files. Alternative
owned-media paths may be supplied with the named environment variables.

| Role | Permanent default and override | Measured identity | Provenance |
|---|---|---|---|
| Unified reference disk (`disk-ref-922`) | `/Users/Shared/macemu/macos922-ref-20261229.dsk`; `NS_SHEEP_DISK_REF_922` (or `NS_RAGE128PS_GAMES_DISK` / `--disk`) | 7,794,071,040 bytes; sha256 `ed8809c50dbb7cd2adfd266997a8bd35779a78959697db76a219fde693dcdff3` | Two-image layout (2026-12-29): `disk-bench-clean` (`macos922-import-source.dsk`) stays for `startup`, `finder-copy`, and clean-install tests; this unified 11-partition image holds MacBench 5.0, iTunes 2.0.4, iMovie 2.0.1 (`Synthetic DV`, Tutorial omitted), Photoshop 7.0.1 (empty prefs), AppleWorks 6.2, Quake 3 Demo, CarbonLib 1.6, `/Benchmarks` (CINEBENCH 2003, Speedometer 4.02, AltiVec Fractal Carbon, Audion 3), `/Games` (GLTron, 3D Pinball Demo), and `p8..p11` Deus Ex / Sacrifice partitions plus the stock NDRV at offset 162151296. Styled with the blueprint diagnostic wallpaper (`SheepStation Reference`), 5 stock Apple Desktop aliases removed, 6 left-column Desktop shortcuts (`Benchmarks`, `Games`, `Quake 3 Demo`, `Adobe Photoshop 7.0`, `AppleWorks 6`, `iMovie`), and 2 `/Benchmarks` aliases (`MacBench 5.0`, `iTunes`). Stored privately as `macos922-ref-20261229-zst`. |
| GLTron 0.70 stock DMG (`disc-gltron-070`) | `/Users/Shared/macemu/bench-media/GLTronStock.dmg`; `NS_SHEEP_DISC_GLTRON_070` | 8,321,024 bytes; sha256 `270ac72dc518caa11d039155f312e38e7846f145312a2c80f48e3119a065097f` | Moved out of ephemeral `gl-spike.q4PrHt/` directory; stored privately as `bench-gltron-070-dmg`. |
| Audion 3.0.2 fixture disc (`disc-audion-302`) | `/Users/Shared/macemu/workloads/audion/audion-302-disc.img`; `NS_SHEEP_DISC_AUDION_302` | 13,604,864 bytes; sha256 `81ba115fb81fd63227c0d5af9b37ec63ce28063f73557e2e19583c5c638faf20` | Panic Audion 3.0.2 plus `audion-fixture-30s.aiff`; stored privately as `bench-audion-302-disc`. |
| Legacy games disk (superseded by `disk-ref-922`) | `/Users/Shared/macemu/macos922-games-installed.dsk` | 7,794,071,040 bytes; sha256 `6f8b7cf3840ad837843b5a888ca397e466a6157de38126e262d080538c70d56a` | Retained in the maintainer's private store as `macos922-games-installed` for historical reference (re-pinned 2026-10-19; earlier 2026-08-24 pin was `e5c110ef...`). |
| Deus Ex optical | `/Users/Shared/macemu/Deus Ex.toast`; `NS_RAGE128PS_DEUS_EX_OPTICAL` | 672,724,992 bytes; sha256 `f1d5844b6cf00e8fa680748232779180913ca4c76520a1884e27f62da5ffb7f1` | User-owned Deus Ex retail Toast image; used as authentic optical content and as the source of optional Maps/Textures staging. |
| Sacrifice optical | `/Users/Shared/macemu/Sacrifice [Mac].ISO`; `NS_RAGE128PS_SACRIFICE_OPTICAL` | 679,229,440 bytes; sha256 `3766eb0b07d92a54fd03e624b386340fc8368cebbc723f69d03331abe9f6aefe` | User-owned Sacrifice retail ISO; attached as the census optical device. |

No image or extracted proprietary file belongs in Git. The defaults describe this machine's durable
asset home, not downloadable project fixtures.

To fetch, unpack, and verify the unified reference image from the private `newsheep-assets` repo:

```bash
python3 nsassets.py fetch macos922-ref-20261229-zst --out /tmp/macos922-ref-20261229.dsk.zst
zstd -d /tmp/macos922-ref-20261229.dsk.zst -o /Users/Shared/macemu/macos922-ref-20261229.dsk
chmod 0644 /Users/Shared/macemu/macos922-ref-20261229.dsk
SheepShaver/tools/sheep doctor
```

## ATI census evidence and disposable work

Census evidence now defaults to
`SheepShaver/e2e/artifacts/rage128ps-<game>-<timestamp>-<pid>/`, which is git-ignored but not managed
by macOS `$TMPDIR` purging. `--artifact-dir` selects another durable directory and refuses to reuse
an existing one. The 7.3 GB copy-on-write games clone remains isolated under `$TMPDIR` and is removed
at teardown; `--keep-work` is the explicit diagnostic opt-out and prints the retained path.

## Rule: a receipt may not depend on an instrument that lives only in a run directory

The same purge that erases a staged *asset* also erases a staged *instrument*, and an erased
instrument takes its evidence's reproducibility with it. Realised 2026-09-08/[#1232](https://github.com/khawkins98/NewSheep/issues/1232): accepted [#1151](https://github.com/khawkins98/NewSheep/issues/1151)
QEMU packets are attributed to a per-run supervisor that emitted `supervision.jsonl` and provided
exact-PID custody plus the ability to stop the rig before its terminal probes. That supervisor lived
in the packet's own `/private/tmp` directory; `git grep supervision.jsonl` matched one prose file and
nothing that produced it.

**The rule:** if a result's properties depend on a script, wrapper, supervisor or harness, that
script lives in the tree (for QEMU-rig work, `SheepShaver/tools/`) before the result is banked. A
copy inside the packet is a convenience, never the home. A packet may only cite an instrument by a
tracked path plus a commit — never by a `/tmp` path alone.

**Re-labelling is the fallback, not the fix.** Committing the mechanism afterwards does NOT make the
old receipts reproducible: `SheepShaver/tools/qemu_oracle/qemu-supervise.py` ([#1232](https://github.com/khawkins98/NewSheep/issues/1232)) is a *new* tool whose record
shape was derived from what those packets claim. It is not what produced them, and the affected
receipts still stand on their original custody, not on it.

## Maintainer machine inventory (not setup guidance)

Everything in this section describes **one maintainer's machine**: files under
`/Users/Shared/macemu/` and `~/Downloads/`. It is a provenance record for research that cites those
paths, not a list of things to download or where to put them. Contributors and users follow
[`GETTING-STARTED.md`](../../GETTING-STARTED.md) and [`INSTALLER-MEDIA.md`](../../INSTALLER-MEDIA.md);
the launcher finds staged assets through [`assets/README.md`](../../../assets/README.md), not these
paths. Rebuild recipes, the RECIPE/PARTIAL/IRREPLACEABLE status of each maintainer disk, and which
ones are in the private store are in [`MAINTAINER-MEDIA-RECIPES.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/planning/newsheep/MAINTAINER-MEDIA-RECIPES.md)
([#2527](https://github.com/khawkins98/NewSheep/issues/2527)).

### ROMs held on the maintainer machine (the "Mac OS ROM" disk-image files — type `tbxi`)

| File | Size | Notes |
|---|---|---|
| `/Users/Shared/macemu/newworld-roms/Mac OS ROM 9.2.2 Universal.rom` | 2,782,462 B | **Supported path.** [#391](https://github.com/khawkins98/NewSheep/issues/391) exact admitted v02.28 family, read from the 9.2.2 media itself; paired compatibility profile boots universal 9.2.2 media. |
| `/Users/Shared/macemu/1998-07-21 - Mac OS ROM 1.1.rom` | 1.8 MB | NewWorld v1.1 (1998). Pre-parcels era. Advanced: the OldWorld 8.6 path. |
| `/Users/Shared/macemu/newworld-roms/2001-07-30 - Mac OS ROM 8.4.rom` | 2,552,522 B | [#391](https://github.com/khawkins98/NewSheep/issues/391) exact admitted v02.24 family; paired compatibility profile boots 9.2.1 media. |
| `/Users/Shared/macemu/2001-12-19 - Mac OS ROM 9.0.1.rom` | 2.6 MB | Active diagnostic ROM; all M-series RE is against this. Self-reported `MacOSROMFile-version`=`9.0f2` (measured, [#214](https://github.com/khawkins98/NewSheep/issues/214)) — genuinely a 9.0.x-era ROM, not a mislabeled 9.2.x build. |
| `/Users/Shared/macemu/MacOS-ROM-9.0.4-G4-extracted.rom` | 2,430,604 bytes | [#436](https://github.com/khawkins98/NewSheep/issues/436) measured 9.0.4-media / v02.13 witness; logical asset `rom-newworld-904-v0213`; unadmitted until PR [#438](https://github.com/khawkins98/NewSheep/issues/438) completes. |

Decompressed dumps + manifest: the maintainer's [dumps root](#developer-dumps-root) (`rom901.bin` PATCHED, `rom901_inventory.bin` RAW).

On 2026-09-23 a disk cleanup gzipped 81 retained 256 MiB RAM dumps and two large logs in place
(`X` became `X.gz`, lossless). The full list is `/Users/Shared/macemu/dumps/CLEANUP-20260923.md`.
Older records still cite the uncompressed name, including `addresses.tsv` rows and source comments.
If a cited `*-ram-at-exit.bin` is missing, look for `*-ram-at-exit.bin.gz` and run `gunzip -k`
before a tool that reads raw bytes. The same cleanup deleted 16 disposable run clones of the
canonical disks it names; rebuild a clone from that canonical source.

**Key fact:** these are System-Folder *files*, not hardware ROM extracts. NewWorld's hardware boot
ROM (OpenFirmware) is synthesized by SheepShaver and is NOT needed as a file. The Trampoline ELF is a
**parcel inside these files** (parcels-based for 9.1+; the 9.0.x layout differs — Task-0 confirms).

### NewWorld "Mac OS ROM" file collection in the maintainer's `~/Downloads` (found 2026-06-14)

`~/Downloads/New_World_Mac_Roms/New World ROM/` holds the **full ROM-file progression 1998→2003**.
**Load-bearing fact: the filename version is the "Mac OS ROM" *file* version, NOT the Mac OS system
version** (separate version tracks). Dates place the late ones in the 9.2 era:

| ROM file | Date | md5 | Likely OS era (verify via `tbxi`) |
|---|---|---|---|
| Mac OS ROM 8.4 | 2001-07-30 | `f97d4382…` | Mac OS **9.2 / 9.2.1** |
| **Mac OS ROM 9.0.1** | 2001-12-19 | `66210b4f…` | Mac OS **9.2.2** — **== our active project ROM** (byte-identical) |
| Mac OS ROM 9.1.1 | 2002-04-08 | `c5f7aaaf…` | post-9.2.2 |
| Mac OS ROM 9.6.1 | 2002-09-03 | `3c08de22…` | post-Apple / community-rebuilt (cf. elliotnunn/newworld-rom builds "9.6.1") |
| (1.1 … 7.5.1) | 1998–2001 | — | 8.1 → 9.1; useful for the Q0-D parcels-layout diff |

**Reframe — REFUTED (`tbxi` internal version strings, measured 2026-07-10, issue [#214](https://github.com/khawkins98/NewSheep/issues/214)):** the
speculative theory that our "9.0.1 ROM" might secretly be a 9.2.2-era build (based on its Dec-2001
date) does **not** hold. `tbxi dump` exposes each ROM's own `macos`/`MacOSROMFile-version` DeviceTree
property — the ROM's self-reported identity, independent of the filename:

| ROM file | `MacOSROMFile-version` (self-reported) |
|---|---|
| `2001-07-30 - Mac OS ROM 8.4.rom` | `8.4f1` |
| `2001-12-19 - Mac OS ROM 9.0.1.rom` (**our active ROM**) | `9.0f2` |
| `2002-04-08 - Mac OS ROM 9.1.1.rom` | `9.1f3` |

The self-reported version tracks the filename exactly across all three samples — **the filenames are
accurate.** Our active ROM genuinely identifies itself as `9.0f2` ("Mac OS ROM 9.0.1", final build 2),
not a 9.2.x build. See `docs/archive/2026-07/planning/newsheep/2026-07-10-issue-214-asset-pairing-decision.md` for the
full method + the pairing decision this unblocks ([#214](https://github.com/khawkins98/NewSheep/issues/214)).

**Impact on the version strategy (Q0-D / brainstorm):** "source the 9.2 ROM first" is **effectively
solved** — we hold multiple 9.2-era ROM files AND the cross-version set to answer the parcels-layout
transfer question by direct diff. Both Task-0 instruments can run on 9.2 (static RE on the in-hand
9.2-era ROM; QEMU already boots 9.2.1). **Action:** copy this set into the project asset area + a
manifest; `tbxi`-verify each ROM's internal OS version; pick the canonical 9.2.x ROM for the RE.

### ✅ R2 — the 9.2 system-software gap: RESOLVED (9.2.x install ISOs in the maintainer's `~/Downloads`, found 2026-06-14)

- The ROM file ≠ the OS. To boot 9.2 in SheepShaver (NS_M18 Stage 4: disk System/Enabler IM-init in the
  loop) we need genuine **Mac OS 9.2.x system software**. `/Users/Shared/macemu/macos-8-6.dsk`
  contains Mac OS 8.6 (do not use it for 9.2).
- **Found in `~/Downloads/` (verified bootable Apple-partitioned PPC CD images, `file` + `hdiutil`):**

  | ISO | Size | md5 | Notes |
  |---|---|---|---|
  | `~/Downloads/Apple Mac OS 9.2.1/macos_921_ppc.iso` | 640 MB | `3f129e037bfd1c08b45a34424a747025` | Apple_HFS + real CD boot drivers (Apple_Driver43_CD / ATAPI). |
  | `~/Downloads/macos-922-uni/macos-922-uni.iso` | 579 MB | `2cfb856b1678336493301bec0a0ecdfa` | **9.2.2 universal** (Toast 5.2 HFS Builder volume); prime Stage-4 target. |

  (Also present as `.7z`: `Apple Mac OS 9.2.1.7z`, `macos-922-uni.zip`, `Apple-Mac-OS-9-2.1.7z`.)
- **Action when Stage 4 opens:** symlink/copy the chosen ISO into the project asset area
  (`/Users/Shared/macemu/`), record md5 in the asset manifest, and confirm it boots far enough under the
  S1+S2+S3 stack to run IM-init. The Stage-4 HARD-BLOCK in the program plan is now **cleared** (asset in
  hand); booting it is gated on S1–S3 landing, not on sourcing.

## Developer dumps root

Evidence runs, captures, RAM images and decoded ROM dumps go in one per-developer folder, the
**dumps root** ([#3646](https://github.com/khawkins98/NewSheep/issues/3646)). Every tool asks one resolver,
[`sheeplib/dumps.py`](../../../SheepShaver/tools/sheeplib/dumps.py) (shell callers source
[`ns-dumps-root.sh`](../../../SheepShaver/tools/ns-dumps-root.sh)); none names a path of its own.
First hit wins:

1. `NS_DUMPS_DIR` in the environment.
2. The `dumps` key of a `[dirs]` table in `~/.config/sheep/assets.toml`, the same per-user file
   that holds `[paths]` asset overrides:

   ```toml
   [dirs]
   dumps = "/Volumes/Scratch/sheep-dumps"
   ```

3. `~/Library/Application Support/SheepStation-dev/dumps`, created on the first write.

There is no fallback to a shared folder. `SheepShaver/tools/sheep doctor` prints the resolved root
as `dumps-root` with its source (`env`, `config` or `default`) and whether it exists and is
writable; the finding never gates. `dumps-trim.py`, `tools/dump-manifest.sh`, `ss-vmon-census.py`
and `ns-load-ab` (its default `--evidence` folder) all use it.
Paths in issues and evidence docs that start with the maintainer's own root are records of that
machine; see [CONTRIBUTING](../../../CONTRIBUTING.md#maintainer-host-specifics).

## Evidence dump trim rule

The dumps root fills the disk. Trim with `SheepShaver/tools/core/dumps-trim.py` (dry run by default;
`--apply` deletes); it trims the resolved root unless `--dumps` names another.

- Logs, JSON, text, PNG and anything under 50 MB are always kept.
- Large binaries (RAM images, `.dsk`/`.img`/`.iso`/`.bin` captures, core dumps) may be trimmed when the folder is
  older than 7 days AND its linked issue is closed, or older than 30 days. Linkage is the folder name (`i2604-...` is
  [#2604](https://github.com/khawkins98/NewSheep/issues/2604)) or an issue number in a README inside it.
- Never trim a folder named in an OPEN issue body or comment, or in `docs/` on `origin/main`. If `gh` or `git` cannot
  answer, the folder is protected (fail closed).
- Never trim files modified in the last 24 h or whose path appears in a running process's argv (running slots and
  worktrees).
- Every `--apply` writes `dumps/TRIM-<date>.txt` first: size, sha256 prefix, path.
- Apple-derived images may be deleted; they are local only and nothing is uploaded. The maintainer decides when to
  run `--apply`.

## Tooling

| Tool | Repo | Role for us | Installed? |
|---|---|---|---|
| `tbxi` | github.com/elliotnunn/tbxi (PyPI: `tbxi`) | `tbxi dump <rom>` → tree exposing OF bootinfo, **Parcels (incl. Trampoline ELF)**, 4 MB PPC ROM, 3 MB 68k ROM; `tbxi build` repacks. Operates on the Mac OS ROM file we hold. **Primary effort tool.** | ☐ `pip install tbxi` |
| `tbxi-patches` | github.com/elliotnunn/tbxi-patches | Library of scripts that patch the Mac OS ROM — the Route-B enabler (patch the Trampoline/nanokernel parcels offline). | ☐ |
| `newworld-rom` | github.com/elliotnunn/newworld-rom | Builds a Mac OS ROM *from* a 4 MB hardware Power Mac ROM + PEFs. **NOT a no-extract path** — reference for structure / repack only, not for obtaining a ROM. | n/a (reference) |
| capstone (PPC BE) | (already used) | Disassemble the extracted Trampoline ELF / nanokernel. | ✅ in use |
| QEMU mac99 rig | `SheepShaver/tools/qemu_oracle/qemu-rig.sh` + `qemu-mon.py` | Behavioral oracle: QEMU boots real 9.2 via the real OF+Trampoline+nanokernel. Format/semantics only — NEVER an address oracle (MacIO 0x80000000 ≠ ours; OpenBIOS ≠ Apple OF pre-NK). | ✅ in repo |

## Code touchpoints (where NewSheep work lands)
- `NS_NW_TRAMPOLINE` synthesis + `NS_NW_*` gates — `SheepShaver/src/kpx_cpu/sheepshaver_glue.cpp`,
  `rom_patches.cpp`, `src/machine/`.
- Machine description / device tree: `docs/planning/machine/CORE99-MACHINE-DESCRIPTION.md`.
- All new code behind an env gate + `MachineProfileIsNewWorld()`; paravirtual byte-identical;
  `make test-jit` = 100.
