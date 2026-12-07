# shared/ - common macemu code

These files are the **shared infrastructure** SheepShaver inherited from the upstream
[macemu](https://github.com/cebix/macemu) project: the cross-platform substrate
(VM/memory allocation, signal handling), SLiRP user-mode networking, video blitting,
prefs, ext-fs, the CD-ROM/disk/SCSI/serial/audio device glue, the vendored tinyxml2
parser, and shared headers.

Historically these lived under `BasiliskII/src/` and SheepShaver symlinked them in
directly. When BasiliskII (the 68K emulator) was retired from this project (2026-06 -
it didn't build on Apple Silicon and only added complexity), this common code was
**pulled out here into `shared/`** so SheepShaver is self-contained and the shared
origin is explicit. SheepShaver's source tree symlinks into this folder.

Provenance: upstream macemu (Christian Bauer et al.), under the original licenses -
see the file headers and `docs/UPSTREAM-LINEAGE-SYNC.md`.
