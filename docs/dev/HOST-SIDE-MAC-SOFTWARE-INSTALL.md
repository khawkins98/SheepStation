# Installing classic Mac software onto a disk image — host-side, forks intact

> Put `.hqx`/`.sit` archives into an HFS image without booting the emulator. This
> pre-populates E2E disks. Preserve **resource forks and type/creator** or apps will
> not launch. Verified on macOS arm64; Linux notes are at the end.

## TL;DR pipeline

For SheepStation, choose **Insert Software** to stage an archive, folder, or supported
classic Mac disk image. DMGs are decoded with macOS's `hdiutil` into raw disc sectors,
then checked by the ordinary media validator. This preserves the filesystem's resource
forks and Finder metadata without mounting the source or extracting its files. Read-only
UDRO and compressed UDZO containers are covered by regression tests; conversion does not
make an arbitrary modern Mac image compatible with Mac OS 9. The source is never modified.

The manual archive-to-HFS recipe below is for preparing classic HFS test fixtures.

```
download .hqx/.sit  →  unar (decode, keeps forks as xattrs)  →  repackage as MacBinary II
                    →  hformat the disk image  →  hcopy -m onto it  →  verify with hdir
```

`hcopy` without `-m` drops resource forks and marks files `????/UNIX`; apps will not
launch. Always use **MacBinary** (`-m`).

---

## 0. Tools

- **`unar` / `lsar`** (The Unarchiver, `brew install unar`): decode BinHex, StuffIt, and Compact Pro while keeping Mac forks. Replaces unavailable Homebrew `macutils`/`hexbin`.
- **`hfsutils`** (`brew install hfsutils`): `hformat`, `hmount`, `humount`, `hcopy`, `hdir`, `hls`, `hcd`, `hdel`.
  Classic **HFS only** (not HFS+), good for small test volumes. Isolate state with a throwaway `HOME`:
  `export HOME=/tmp/hfs_scratch && mkdir -p "$HOME"`.

## 1. Download

Sources are usually `.hqx` or `.sit` (often a `.sit` inside `.hqx`). Download with
`curl -L -A Mozilla/5.0 <url> -o file.hqx`.
A valid `.hqx` starts with `(This file must be converted with BinHex 4.0)`.

## 2. Decode with `unar` (forks land as xattrs)

```bash
lsar "AltiVec Fractal Carbon.hqx"          # inspect: shows the entries + (… , rsrc) fork sizes
unar -force-overwrite "AltiVec Fractal Carbon.hqx" -o /tmp/extract
```

On macOS, extracted forks are extended attributes: the file is the data fork;
`com.apple.ResourceFork` is readable at `"<file>/..namedfork/rsrc"`; and the 32-byte
`com.apple.FinderInfo` stores type, creator, flags, and location. Read it with
`xattr -px com.apple.FinderInfo "<file>"`.

Confirm with `ls -la@ "<file>"` — you should see `com.apple.ResourceFork` and `com.apple.FinderInfo`.

## 3. Repackage as MacBinary II

MacBinary II carries the **data fork, resource fork, and type/creator** in one file.
`hcopy -m` unpacks it onto HFS. Build it from those pieces:

```python
import os, struct, subprocess
src  = "/tmp/extract/AltiVec Fractal Carbon"
name = os.path.basename(src)
data = open(src, "rb").read()
try:    rsrc = open(src + "/..namedfork/rsrc", "rb").read()   # macOS resource-fork path
except FileNotFoundError: rsrc = b""
try:    finfo = bytes.fromhex("".join(
            subprocess.check_output(["xattr","-px","com.apple.FinderInfo",src], text=True).split()))
except Exception: finfo = b"\x00"*32
finfo = (finfo + b"\x00"*32)[:32]

h = bytearray(128)
nb = name.encode("mac_roman")[:63]
h[1] = len(nb); h[2:2+len(nb)] = nb
h[65:69] = finfo[0:4]            # type
h[69:73] = finfo[4:8]            # creator
h[73:74] = finfo[8:9]            # Finder flags (high byte)
h[75:79] = finfo[10:14]          # icon location v/h
h[79:81] = finfo[14:16]
struct.pack_into(">I", h, 83, len(data))    # data fork length
struct.pack_into(">I", h, 87, len(rsrc))    # resource fork length
mt = int(os.stat(src).st_mtime) + 2082844800   # Unix -> Mac (1904) epoch
struct.pack_into(">I", h, 91, mt); struct.pack_into(">I", h, 95, mt)
h[101:102] = finfo[9:10]         # Finder flags (low byte) — MacBinary II
h[122] = 129; h[123] = 129       # MacBinary II version / min-version-to-read
def crc16(b):                    # CRC-16-CCITT (XMODEM), poly 0x1021, init 0
    c = 0
    for x in b:
        c ^= x << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if (c & 0x8000) else (c << 1) & 0xFFFF
    return c
struct.pack_into(">H", h, 124, crc16(bytes(h[0:124])))
pad = lambda b: b + b"\x00" * ((128 - len(b) % 128) % 128)   # forks padded to 128-byte multiples
open("/tmp/app.bin", "wb").write(bytes(h) + pad(data) + pad(rsrc))
```

**Gotchas:**
- `os.getxattr` is **Linux-only** — on macOS Python use the `xattr` *command* (as above).
- The CRC at offset 124 matters; some readers reject a bad one. The loop above is the right CCITT/XMODEM CRC.
- Forks are each **zero-padded to a 128-byte boundary**; the header is exactly 128.

## 4. Format the disk image (raw HFS — SheepShaver mounts it)

```bash
mkfile -n 1g /Users/Shared/macemu/e2e-apps.dsk        # sparse blank; (Linux: truncate -s 1G …)
export HOME=/tmp/hfs_scratch && mkdir -p "$HOME"
hformat -l "E2E Apps" /Users/Shared/macemu/e2e-apps.dsk
```

`hformat` makes a **raw HFS volume** (no Apple Partition Map). SheepShaver mounts it directly:
a second `disk` line booted without an “unreadable — Initialize?” prompt (`modal=False`).
Do not initialize it in the emulator.

## 5. Copy the app onto the volume — **`-m` (MacBinary), always, for apps**

```bash
hmount /Users/Shared/macemu/e2e-apps.dsk
hcopy -m /tmp/app.bin ":AltiVec Fractal Carbon"     # -m = MacBinary -> restores forks + type/creator
hdir ; humount
```

`hdir` verifies type/creator and a **non-zero resource fork**:

```
f  APPL/ddPF      8126    169060   AltiVec Fractal Carbon     ← good: APPL type, 8126-byte rsrc fork
f  ????/UNIX         0    169060   AltiVec Fractal Carbon     ← BROKEN: plain hcopy, no rsrc, wrong type
```

`????/UNIX` and resource fork `0` mean plain `hcopy`; redo with MacBinary and `-m`.

## 6. Launching it (no alias needed)

To run an app that lives on an attached data volume, you don't need a Startup-Items alias (aliases are
painful to forge host-side). Classic Finder supports **keyboard type-select**, so drive it over VNC:

```
boot a boot-to-Finder OS 9 disk → at the Finder, type the volume name (e.g. "E2E") → ⌘O  (open volume)
  → in its window, type the app name (e.g. "AltiVec") → ⌘O  (launch)
```

The guest-UI introspection (`NS_UI_DUMP_DIR`, `SheepShaver/docs/UI-INTROSPECTION.md`) confirms each
window/app appears, so the scenario can gate on facts rather than fixed coordinates.

## 7. Installing a *system library* that ships only as an SMI installer (e.g. CarbonLib)

Some dependencies (notably **CarbonLib** — Carbon apps need ≥1.3; OS 9.0.4 ships ~1.0.x) come **only**
as a self-mounting installer image (`.smi`, a *compressed NDIF*). You **cannot** crack it host-side —
`unar` and `hmount` both fail on the compressed NDIF, and there's no droppable extension inside to
`hcopy`. There are three viable paths, in order of reuse value:

**(a) Reuse a pre-extracted extension (best — do this once, then never again).** Once CarbonLib is
installed on *any* disk, extract the `CarbonLib` extension as a MacBinary and keep it as a shared
asset; thereafter installing it is a one-line `hcopy -m` into a System Folder — no SMI, no boot:
```bash
# extract once (from a disk that already has it):
hmount /path/to/disk_with_carbonlib.dsk
hcopy -m ":System Folder:Extensions:CarbonLib" /Users/Shared/macemu/CarbonLib_1.6_extension.bin
humount
# reuse forever (clean, host-side, no installer):
hmount /path/to/target_boot.dsk
hcd ":System Folder:Extensions"; hdel "CarbonLib"   # drop the older bundled CarbonLib first
hcopy -m /Users/Shared/macemu/CarbonLib_1.6_extension.bin ":CarbonLib"
humount   # hdir should show  INIT/cbon  602351  3521150  CarbonLib   (1.6, Jun 2002)
```
**Validated end-to-end (2026-06-06):** a clean clonefile of `macos9_fresh.dsk` + the one `hcopy -m`
above upgraded its bundled CarbonLib 1.0.x (Feb 2000) → 1.6 (Jun 2002), confirmed by `hdir`. **Caveat:**
`hfsutils` writes **HFS only** (`BD` volume signature at byte 1024); `macos9_fresh` is HFS so this works.
An **HFS+** (`H+`) boot disk can't be written by `hcopy` — there, boot the SMI installer (path (b)) or
copy the extension in the emulator. Check the format with `hexdump -s 1024 -n 2 <disk>`.
`/Users/Shared/macemu/CarbonLib_1.6_extension.bin` is kept in the shared asset dir (alongside the
ROMs/disks — not in git) for exactly this; the `.sit` it came from is at `CarbonLib_1.6.sit`.
Source for the .smi if you ever need to re-extract: **archive.org** has a *token-free* direct download
(`archive.org/download/tucows_207427_CarbonLib/carbonlib.sit` — verified CarbonLib 1.6); macintoshgarden
links are browser-session-token-protected and 410 to `curl`.

**(b) Drive the SMI installer over VNC with introspection (how (a)'s artifact was produced).** Boot a
*dedicated writable* workload master (a copy of your OS-9 disk — never a master you care about; the
install must persist so it's booted writable, not a per-run clonefile copy). Then drive the standard
Apple Installer flow. Two non-obvious gotchas, both learned the hard way:
- **The SMI's license alert IS a `dialogKind` dialog** → introspection sees its "Agree" button, click it
  by name. But the **Apple Installer's own "Continue"/"Install" panels are movable-modal/document
  windows** whose controls the *dialog-only* introspection couldn't see — so drive those with **Return**
  (they're the default button). (This gap motivated emitting window control-list items — see
  `UI-INTROSPECTION.md`; with that, the panel buttons are now findable by name too.)
- **Poll for each button, don't assume timing** — the self-mount + each installer panel appears
  seconds apart; a one-shot "click Agree now" misses it. Re-create the writable master between attempts
  (a forced-killed partial install leaves it dirty → next boot stalls in Disk First Aid).

Worked example, since deleted: [`run_carbonlib_install.py`](https://github.com/khawkins98/SheepStation/blob/88e7e884a/SheepShaver/e2e/run_carbonlib_install.py).

**(c) Let a human run the `.smi` installer** in an interactive SheepShaver (~2 min) and hand you the
disk — then do (a) to capture the reusable extension. Always the sure thing.

---

## Linux host notes (upstream ARM64 — to verify)

- `unar`/`lsar` exist on Linux (`apt install unar`), but Linux has no native resource fork: `unar`
  typically writes the resource fork as an **AppleDouble** `._<name>` sidecar (or under `__MACOSX/`).
  Read the resource fork from the `._` file's AppleDouble payload, and FinderInfo from its header,
  instead of `/..namedfork/rsrc` + the `xattr` command. The MacBinary repackaging (§3) and
  `hformat`/`hcopy -m` (§4–5) are otherwise host-OS-agnostic.
- `mkfile` is macOS-only → use `truncate -s <size> file` on Linux.

## See also
- `SheepShaver/docs/UI-INTROSPECTION.md` — driving the launched app by its real menus/windows.
- `SheepShaver/e2e/README.md` / `assets/README.md` — the two-disk (boot + attached apps) harness model.
- `docs/dev/MACOS9-STRESS-WORKLOADS.md` — the catalog of apps worth installing this way.
