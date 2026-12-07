# E2E assets

**`make e2e` does not use this directory.** It boots the supported Mac OS 9.2.2 lifecycle
(profile `newworld-e2e-v0228`) from two pinned entries in
[`SheepShaver/tools/assets.toml`](../../tools/assets.toml):

| Asset | What you supply | How it resolves |
|---|---|---|
| `iso-922` | Your universal Mac OS 9.2.2 installer image (607,023,104 bytes). | `$NS_SHEEP_ISO_922`, then `assets/macos-922-universal.iso` at the repository root, then `[paths] iso-922` in `~/.config/sheep/assets.toml`, then the search defaults in `assets.toml`. |
| `rom-newworld-922` | Nothing. | A staged copy if you have one; otherwise the matching `<sha256>.rom` in the SheepStation ROM cache (`~/Library/Caches/SheepStation/roms`); otherwise it is extracted from `iso-922` and cached there. |

`SheepShaver/tools/sheep doctor` shows where each one resolved, for example
`[derived from iso-922]` or `[from ROM cache]`. `make e2e-setup` fails only if these two do not
resolve or the e2e venv is missing.

## Optional slots in this directory

The files below serve the optional, softly deprecated OldWorld tier and the benchmark. `make
e2e-setup` reports a missing one as a warning, never a failure. Put symlinks or copies here; the
harness finds them automatically. This directory and README are tracked; other contents are
ignored.

| File (place here) | What it is | Used by | Default size |
|---|---|---|---|
| `rom.rom`   | An **OldWorld PowerPC Mac ROM** (e.g. a "Mac OS ROM 1.1" dump). | `make e2e-oldworld`, `make e2e-bench` | ~2 MB |
| `smoke.iso` | A **read-only bootable Mac OS 8.x CD** image that boots to a Finder desktop. | `make e2e-oldworld` | ~600 MB |
| `bench.dsk` | A **writable Mac OS 9 disk image with Speedometer 4.02** installed (small/stripped). Copied per run (APFS clonefile) so the master stays pristine. | `make e2e-bench` (and `make e2e-oldworld` with `NS_E2E_MEDIUM=disk`) | ~1 GB |
| `finder.dsk` | *(opt-in)* A **writable disk that boots straight to the Finder**, with **no startup application**. Distinct from `bench.dsk`, whose Speedometer keeps the menu bar and the keyboard, so a scenario that must type *at the Finder* cannot use it. Copied per run. | `make e2e-modifier-fidelity` | any |

Without them, `tools/gates.sh full` reports its `e2e-oldworld` gate as UNMEASURED rather than
FAIL, and continues with the 9.2.2 gates.

### How the harness finds a slot (resolution order)

1. The env var, if set: `NS_E2E_ROM` / `NS_E2E_ISO` / `NS_E2E_DISK` / `NS_E2E_FINDER_DISK`
   (CI / overrides).
2. **This directory**: the named files above (symlinks work), then the first `*.rom` / `*.iso` /
   `*.dsk`. `finder.dsk` is opt-in and exact-name only, so an unrelated disk cannot enter a Finder
   scenario.
3. A legacy shared default under `/Users/Shared/macemu/` (back-compat for existing setups).

A tier whose slot is missing fails fast with a link here.

### Quick setup (symlink your existing files)

```bash
cd SheepShaver/e2e/assets
ln -sf "/path/to/Mac OS ROM 1.1.rom"         rom.rom
ln -sf "/path/to/Mac OS 8.6 install CD.iso"  smoke.iso
ln -sf "/path/to/e2e-macos9-mini-boot.dsk"   bench.dsk   # OS 9 boot disk (+ Speedometer)
# optional extended-workloads volume, attached as a second disk (Word/Fractal/POV-Ray):
# ln -sf "/path/to/e2e-apps.dsk"             apps.dsk
# optional boots-to-Finder disk (no startup app) for keyboard-fidelity scenarios:
# ln -sf "/path/to/e2e_master.dsk"           finder.dsk
```

`sheep doctor --fix` (what `make e2e-setup` runs) offers to link candidates it finds in
`/Users/Shared/macemu`, `~/Downloads` and `~/Documents`, and only after you answer a prompt.

## Where to get them

The project does not distribute them: the ROMs and system media are Apple-copyrighted, and disk
images are built locally. `SheepShaver/tools/assets.toml` records each pinned asset, its staging
name, expected size and checksum, and how to obtain or derive it; `SheepShaver/tools/sheep doctor`
reports what is available.
