# `ApiCompatFileMgrProbe`: portable Mac OS 9 File Manager compatibility probe

Issue [#205](https://github.com/khawkins98/SheepStation/issues/205) Section 9A File Manager Data &
Resource Fork compatibility pilot. This trap-free Retro68 guest probe captures deterministic Mac
OS 9 File Manager and Resource Manager behavior for comparison by
[`SheepShaver/tools/api-compat/`](../api-compat/README.md) under probe ID
`filemgr-dual-fork-rsrc-v1`.

## Portability contract

The **same binary** must run unmodified on a physical PowerPC Mac with Mac OS 9.2.2 and inside
SheepStation. To keep that true, `api_compat_filemgr_probe.c`:

- uses only documented Toolbox, File Manager, Resource Manager, Gestalt, Process Manager and Name
  Registry (`NameRegistryLib`) calls (`Multiverse.h` + standard C headers);
- includes nothing from `guest-tools-launcher/` or the testbench headers;
- reads no SheepStation low-memory signature;
- contains no inline assembly.

`SheepShaver/tools/tests/test_api_compat_filemgr.py` enforces this with a static audit of every
source in this directory, plus a positive control proving the audit catches planted traps. When a
build is present, the same test checks that the binary's PEF data fork carries no testbench EmulOp
stub.

## What it tests

The probe creates a fresh disposable subdirectory (`ApiCompatFM_Tmp`) at the root of the guest
startup volume, runs four deterministic cases from seed `0x5EEDF11E`, and deletes every file and
directory it created before exiting:

1. **`dual_fork`:** Creates `DualFork.dat` (`FSpCreate`), writes deterministic payloads to both
   the data fork (`1536` bytes via `FSpOpenDF`) and resource fork (`768` bytes via `FSpOpenRF`),
   reads both forks back into guarded buffers (`64`-byte head/tail sentinels), then overwrites and
   truncates the data fork to `1024` bytes (`SetEOF`) and proves the resource fork remains
   byte-for-byte identical.
2. **`catalog_meta`:** Queries and updates Finder metadata (`FSpGetFInfo` / `FSpSetFInfo`:
   `fdType` `'FMDT'` -> `'FMM2'`, `fdCreator` `'FMPT'` -> `'NSFM'`, `fdFlags` mask `0x2800`),
   inspects logical and physical fork lengths plus `crDat`/`mdDat` via `PBGetCatInfoSync` (with
   zero exact wall-clock timestamp assertions; `cr_dat`/`md_dat` are allowlisted as `timestamp`),
   and exercises directory create (`FSpDirCreate`), rename (`FSpRename`), and delete (`FSpDelete`).
3. **`rsrc_identity`:** Creates `RsrcId.rsrc` (`FSpCreateResFile`), adds two distinct resource
   types sharing the exact same resource ID `128` (`'FMA1'` 512 bytes, `'FMB2'` 384 bytes via
   `AddResource` / `WriteResource`), closes and re-opens from disk (`FSpOpenResFile`), verifies
   `Count1Resources` and independent payloads (`Get1Resource`), removes `'FMA1'` ID `128`
   (`RemoveResource`), and confirms `'FMA1'` returns `NULL` (`noErr` per Inside Macintosh
   `Get1Resource`) while `'FMB2'` ID `128` remains intact.
4. **`error_codes`:** Exercises deterministic File Manager and Resource Manager `OSErr` codes:
   `fnfErr (-43)`, `dupFNErr (-48)`, `eofErr (-39)`, `resNotFound (-192)` (via `HomeResFile` on a
   valid non-resource `Handle`, alongside `Get1Resource` returning `NULL` + `noErr` for an absent
   ID), `bdNamErr (-37)`, and invalid refNum `rfNumErr (-51)`.

Output goes to `api_compat_probe.txt` on a volume named `TestOut` when mounted, otherwise beside
the application. After writing, the probe shows a window titled `API FileMgr Done` (or
`API FileMgr Fail`) and exits on any key or click, or after 30 seconds.

## Route classification

On SheepStation, the local HFS+ startup volume runs stock guest Mac OS 9.2.2 File Manager and
Resource Manager over emulated Core99 ATA (`dev_ata.cpp`). When public Name Registry video
properties identify SheepStation, the probe reports `active_route=sheepstation-guest-fallback`
(`route_basis=nr-guest-file-manager:ata-hfsplus`). Otherwise it reports `hardware-ppc-922`. The
host comparator requires an operator attestation for `hardware-ppc-922`, and keeps both
`hardware-ppc-922` and `sheepstation-accelerated` explicitly `UNMEASURED` until real captures
exist.

## Build

From `SheepShaver/`, with the pinned Retro68 image:

```sh
RETRO68_IMAGE="ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b"
mkdir -p build/api-compat-filemgr-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD/tools/api-compat-filemgr-probe:/src:ro" \
  -v "$PWD/build/api-compat-filemgr-probe:/out" "$RETRO68_IMAGE" sh -lc \
  'set -e; rm -rf /out/* && cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release \
   -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
   && cmake --build /out'
```

The output is `build/api-compat-filemgr-probe/ApiCompatFileMgrProbe.bin` (MacBinary). Never commit
built binaries.
