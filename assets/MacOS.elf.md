# Optional `MacOS.elf` Trampoline override

`MacOS.elf` is the PowerPC Trampoline/NanoKernel payload contained in an admitted NewWorld Mac OS
ROM. It is Apple-copyrighted content and is never distributed by this repository.

## Normal boot contract

No separate file is required. Since [#357](https://github.com/khawkins98/NewSheep/issues/357), the emulator extracts the manifest-matched payload from
the configured ROM when no override is present. The identity table and validation behavior live in
[`trampoline_loader.h`](../SheepShaver/src/include/trampoline_loader.h); accepted local asset names,
sizes, hashes, resolution order, and acquisition notes live only in
[`assets.toml`](../SheepShaver/tools/assets.toml).

## When to stage an override

Stage `assets/MacOS.elf` only to test an explicitly selected payload. A staged file or
`NS_M18_ASSET` takes precedence and is fail-closed: a missing or mismatched override does not
silently fall back to different bytes.

Exercise the override through an explicit profile so ROM, media, prefs, and writable-disk ownership
remain visible:

```sh
SheepShaver/tools/ss-slot-boot.sh --profile heavy-baseline \
  --setenv "NS_M18_ASSET=$PWD/assets/MacOS.elf"
```

Use `SheepShaver/tools/sheep doctor` to see whether an optional override resolves and whether its
identity is accepted. Look for `[S2B-ASSET-FROM-ROM]` in an ordinary boot or the explicit asset
provenance line when an override is selected.
