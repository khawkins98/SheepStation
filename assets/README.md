# Required (proprietary) assets

This folder is where you place the **proprietary input files** the emulator needs but
that we **cannot ship** — Apple-copyrighted ROM and Mac OS content extracted from media
you must legally own.

> **For the supported Mac OS 9.2.2 path you need one file here: the installer.** Copy or
> symlink a universal Mac OS 9.2.2 install image to `macos-922-universal.iso` in this folder,
> or set `NS_SHEEP_ISO_922=/path/to/it`. You do not need a ROM file to boot; the tools read
> the v02.28 ROM from the installer. Which image is accepted, and how to check yours, is on
> [`docs/INSTALLER-MEDIA.md`](../docs/INSTALLER-MEDIA.md). The other entries in the index
> below serve advanced, softly deprecated or maintainer-only paths
> ([`docs/GETTING-STARTED.md`](../docs/GETTING-STARTED.md#4-advanced-and-maintainer-tiers-optional)).

## How this folder works

- Each required asset has a **`<name>.md`** here describing **what it is**, **when it's
  required**, **how to extract/produce it**, and the **exact filename** to drop in.
- The `.md` docs and this README **are tracked** in git.
- The **asset binaries are git-ignored** (see `.gitignore`) — they are never committed.
- Place your local copy in this folder under the **exact filename** in the Index below.

**This folder is now wired in** ([#355](https://github.com/khawkins98/NewSheep/issues/355)). `SheepShaver/tools/assets.toml` declares every asset and
`SheepShaver/tools/sheeplib/assets.py` resolves it in this order — first hit wins:

1. an explicit env override (e.g. `NS_SHEEP_ISO_922` for the 9.2.2 installer; each asset's
   variable is the `env` line of its entry in `SheepShaver/tools/assets.toml`)
2. **this folder**, under the exact filename below
3. `~/.config/sheep/assets.toml` → `[paths] <name> = "/abs/path"`
4. the legacy `/Users/Shared/macemu/…` locations (still honoured, so older recipes keep working)

Check what resolves with **`SheepShaver/tools/sheep doctor`**; `sheep resolve <name>` prints one path.
`sheep setup` will offer to symlink a size-matching candidate it finds in `/Users/Shared/macemu`,
`~/Downloads` or `~/Documents` (up to three levels deep, 30 s at most) into this folder for you.
It searches only for the supported 9.2.2 path's assets unless you pass `--advanced`.

> **Scope, stated plainly:** staging here now feeds `sheep boot`, the slot wrapper's built-in prefs,
> **and** the `prefs-templates/*.prefs` (which use `@asset:NAME@` placeholders since [#361](https://github.com/khawkins98/NewSheep/issues/361)). The one
> thing it does not reach is a **direct** `./SheepShaver` launch, which reads only
> `~/.sheepshaver_prefs` — write that with `make setup`.

## Index

The `Asset` column is the `assets.toml` logical name; the filename is what to drop in here.

| Asset file (stage as) | Logical name | What | Required for | Doc |
|---|---|---|---|---|
| `macos-922-universal.iso` | `iso-922` | Universal Mac OS 9.2.2 install CD image | **The supported path**: SheepStation, bare `sheep boot`, `make e2e`, the golden path | [INSTALLER-MEDIA.md](../docs/INSTALLER-MEDIA.md) |
| `rom-newworld-922-v02.28.rom` | `rom-newworld-922` | The v02.28 `Mac OS ROM` extracted from that installer | Not needed to stage: when absent, `make e2e` takes it from SheepStation's ROM cache or extracts it from the installer ([GETTING-STARTED](../docs/GETTING-STARTED.md#3-make-e2e-and-the-golden-journey)) | `assets.toml` |
| `MacOS.elf` | `trampoline-elf` | PowerPC MacOS image (Trampoline/NanoKernel payload) | **No longer required** ([#357](https://github.com/khawkins98/NewSheep/issues/357)) — the emulator extracts it from the ROM you configure. Stage it only to override. | [MacOS.elf.md](MacOS.elf.md) |
| `rom-newworld-9.0.1.rom` | `rom-newworld` | NewWorld Mac OS ROM 9.0.1 (2001), v02.27 | Advanced: diagnostic profiles, and the machine-suite gate in `tools/gates.sh inner`/`task` (UNMEASURED without it) | `assets.toml` |
| `rom-oldworld-1.1.rom` | `rom-oldworld` | OldWorld Mac OS ROM 1.1 (1998) | Advanced: the softly deprecated paravirtual Mac OS 8.6 path | `assets.toml` |
| `macos-921.iso` | `iso-921` | Mac OS 9.2.1 installer ISO | Advanced: 9.2.1 diagnostic profiles (shared with the QEMU oracle) | `assets.toml` |
| `boot-ata-921-locked.dsk` | `disk-ata-921` | Bootable **locked** APM ATA disk | Advanced: 9.2.1 HEAVY diagnostic profiles | `docs/newworld-boot/HEAVY-BOOT-GUIDE.md` |
| `macos86.dsk` | `disk-macos86` | Mac OS 8.6 HD image | Advanced: the 8.6 path / `oracle-86-cfm-watch` | `assets.toml` |

## See also

- `SheepShaver/tools/assets.toml` — the machine-readable declaration of all of the above,
  including expected sizes/checksums and per-asset acquisition notes.
- `docs/planning/newsheep/ASSETS-AND-TOOLING.md` — full asset & tooling inventory for Operation NewSheep.
- `docs/newworld-boot/HEAVY-BOOT-GUIDE.md` — how to craft the bootable ATA disk.
