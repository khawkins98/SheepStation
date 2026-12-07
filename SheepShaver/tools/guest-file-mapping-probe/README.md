# Classic Mac OS File Mapping probe

This directory specifies a small, guest-native PowerPC CFM application that
tests the public Classic Mac OS File Mapping API.  It is intentionally separate
from SheepShaver instrumentation: a guest-produced `PASS` reports that guest
code obtained a real mapped view and read it correctly across two logical-page
boundaries. Host parsing checks receipt consistency; it cannot authenticate
guest execution or fresh-run provenance.

## File Mapping declarations

Retro68's multiversal interfaces predate `FileMapping.h`.  The narrowly named
`tn2011_file_mapping.h` supplies only the declarations this probe uses: two
opaque IDs, three `OptionBits` aliases, the required constants, and
`FSpOpenMappedFile`, `MapFileView`, `UnmapFileView`, and `CloseMappedFile`.
Its source of truth is Apple's 2001-01-25 [Technical Note TN2011](https://developer.apple.com/library/archive/technotes/tn/tn2011.html),
not a reconstructed emulator interface.  C89-compatible assertions check the
32-bit ABI and every value at cross-compile time; `tn2011_manifest.json` and
`test_tn2011_contract.py` fail if the audited surface drifts.

This compatibility header is intentionally not a general replacement for
Apple's Universal Interfaces `FileMapping.h`.

## Reproduced build

The probe builds as a PowerPC CFM `APPL` using the cached Retro68 container
image with digest
`sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b`
(Retro68 source `83b9c8d2c58f8efb0925a305aca1e0edab2e6571`).  No network access or
toolchain installation is needed when that image is already cached:

```sh
cd SheepShaver/tools/guest-file-mapping-probe
docker run --rm --platform linux/amd64 \
  -v "$PWD:/src" -w /src \
  ghcr.io/autc04/retro68@sha256:e8b6cc8ac3c0cf26dcb299d5396cc7055c102b6bc46b67e2df960453af8ae92b \
  sh -lc 'cmake -S . -B build \
    -DCMAKE_TOOLCHAIN_FILE=/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake \
    -DCMAKE_BUILD_TYPE=Release && cmake --build build --verbose'
```

The products are `build/FileMappingProbe.pef` (raw PEF),
`build/FileMappingProbe.APPL` (AppleSingle-style application), and
`build/FileMappingProbe.bin` (MacBinary with data and resource forks).  The
verified build imports all four File Mapping entry points from `InterfaceLib`.
Container emulation on an arm64 host can print a platform warning; selecting
`--platform linux/amd64` makes that choice explicit.

These host build results do not establish guest behavior.  Do not call the
probe accepted until the MacBinary is staged through the private-COW disk path
and its receipt passes the parser below.

The conservative API sequence is the Mac OS 9.1 subset documented by Apple
Technical Note TN2011: data fork only, entire fork, zero backing base and guard,
read-only access, and `kNilOptions`.  The code deliberately does not use
`kNoProcessMappedFile`.

## Test contract

The application creates `File Mapping Probe Data` beside itself and fills its
data fork with exactly three logical pages.  At offset `i`, the expected byte is

```text
((i * 131) + 17) & 0xff
```

After closing the ordinary File Manager refnum, it opens and maps the entire
data fork.  It reads these offsets before its bulk checksum:

```text
0, P-1, P, P+1, 2P-1, 2P, 3P-1
```

where `P` is `gestaltLogicalPageSize`.  Thus the semantic test crosses two
logical-page boundaries.  It proves mapped-address correctness, not the number
or timing of physical page faults; paging policy can prefetch or retain pages.

The probe computes 32-bit FNV-1a over the expected byte stream, the mapped
view, and a later ordinary File Manager read.  It then unmaps the view, closes
the backing file, reopens the fixture normally, and requires all three digests
to agree.  Cleanup errors fail the test.

## Receipt

`File Mapping Probe Receipt` is the authoritative result.  It contains one
ASCII line beginning `FMAP1`, followed by whitespace-separated `key=value`
fields.  All numeric fields are decimal except `*_raw`, `boundary`, and hashes,
which are lowercase hexadecimal without `0x`.

`verdict=PASS` requires all setup, mapping, boundary, checksum, ordinary-read,
unmap, and close checks to succeed.  A Gestalt value is evidence recorded in the
receipt, never a substitute for calling the API.  Failures use
`verdict=FAIL stage=<stable-stage-name>` and retain every status observed up to
that point; unattempted statuses are `-32768`. After mapping begins, `stage`
preserves the first failed check in execution order, including cleanup and the
ordinary read. Later cleanup/read failures remain visible in their raw statuses;
they cannot replace an earlier mapping, view-length, boundary, or hash failure.
Setup checks retain their existing order. Full success remains `stage=complete`.

`../test_file_mapping_first_failure.py` compiles the actual probe C with Classic API stubs and
executes multiple-failure and PASS cases on the host. It runs in `test-tools-ci`.
This is a control-flow fixture, not guest conformance: pointers and longs use
host widths, the guest ABI declarations are bypassed, and no guest API behavior
or 32-bit checksum conformance is established by the fixture.

Before creating the fixture or calling a File Mapping import, the probe requires
`Gestalt('flmp')` bit 0 (API installed), `Gestalt('vm  ')` bit 0 (VM present),
and `Gestalt('vm  ')` bit 3 (File Mapping enabled). Missing selectors or clear
bits produce an FMAP1 `FAIL` receipt at `flmp_gestalt`,
`file_mapping_api_absent`, `vm_gestalt`, `vm_absent`, or `file_mapping_off`.
This prevents a VM-off system from raising a modal in an unavailable import and
losing the receipt; it does not turn capability absence into a successful API
result. When all capabilities are present, the complete mapping test is unchanged.

Use the host parser without trusting hand-written success text:

```sh
python3 receipt.py /path/to/'File Mapping Probe Receipt'
python3 -m unittest discover -s SheepShaver/tools/guest-file-mapping-probe
```

The parser rejects duplicate/missing fields, unknown verdicts, malformed
numeric values, and incomplete boundary tuples. For `PASS`, it additionally
requires `stage=complete`, zero setup/API/cleanup statuses (including
`flmp_err` and `vm_err`), and `delete_data` equal to `0` or `-43` (file absent).
The 32-bit raw attributes must contain `flmp_raw` bit 0 and `vm_raw` bits 0
and 3. Other capability bits are preserved; parser success does not require
`vm_raw=0000003f` or supply the acceptance journey's independent VM witness.

The producer's page bound is inclusive: `512 <= page <= 1048576`.
`expected_len` must be exactly three pages, and `view_len` must equal it.
All seven boundary bytes must match the pattern and `boundary_ok` must be 1.
The parser independently computes FNV-1a32 over the full expected byte stream
and requires **each** of `expected_hash`, `mapped_hash`, and `ordinary_hash`
to equal that digest; three equal invented hashes are refused. The page bound
limits this computation to three MiB. For example, the 4096-byte-page fixture
has length 12288 and digest `90d1ddc5`.

These success constraints apply only to `PASS`. `FAIL` receipts retain raw
selector errors, unattempted `-32768` statuses, undefined attribute values,
and partial results without imposing success invariants. Extra fields remain
available for future extensions. Host unit fixtures test parser behavior only;
they do not establish File Mapping API acceptance or receipt freshness.

## SheepStation acceptance journey

`run_acceptance.py` is the reproducible [#1151](https://github.com/khawkins98/NewSheep/issues/1151) journey. It makes APFS copy-on-write clones of both the resolved `disk-ata-921` system source and the prepared APM/HFS exchange source, boots those private writable images through `ss-slot-boot.sh` with the reviewed `heavy-finder` profile, drives Finder over the slot-owned VNC endpoint, and requests authentic guest shutdown through the lease-recorded emulator PID. Before launch it records the exact exchange HFS ordinal, APM index, partition start/count, and MDB volume name. It performs no further host read of that clone until the wrapper has exited with authentic Cuda power-down and completed telemetry. It has no ordinary-copy fallback. The lower-level slot front door is deliberate: a probe application volume has no boot blocks, while `sheep --exchange` accepts only bootable ATA/HFS volumes; adding fake boot blocks merely to pass that classifier would weaken the media provenance.

Prepare the exchange source by grafting this directory's `build/FileMappingProbe.dsk` onto an ATA-driver-backed APM base as a separate writable HFS partition, then run:

```sh
SYSTEM="$(SheepShaver/tools/sheep resolve disk-ata-921)"
python3 SheepShaver/tools/guest-file-mapping-probe/run_acceptance.py \
  --system "$SYSTEM" \
  --exchange /private/tmp/ns1151-fmap-exchange-driver/FileMappingProbe-grafted-ata.dsk \
  --volume FileMappingProbe --hfs-ordinal 2 \
  --work /private/tmp/ns1151-file-mapping-acceptance
```

The exchange may contain more than one HFS partition. `--hfs-ordinal` is the one-based ordinal among `Apple_HFS` entries, not the APM map index; the known driver-backed acceptance medium uses ordinal 2 even though its target is APM p8. The harness opens each admitted partition read-only with `sheeplib.hfs.HfsVolume` and rejects an ordinal whose MDB volume name differs. If `--hfs-ordinal` is omitted, the exact `--volume` must identify one and only one HFS partition. After authenticated shutdown it repeats the full census and refuses extraction unless ordinal, APM index, partition start/count, and volume name exactly match the prelaunch identity. It then requires exactly one parent-CNID-2 root catalog file named `File Mapping Probe Receipt`, reads only that data fork, and retains its bytes, SHA-256, CNID, Finder type/creator, and physical extent metadata beside `acceptance.json`. No disk mount or filesystem write is involved; the only new write is the retained host-side receipt artifact.

Finder navigation first reuses the exchange E2E's desktop-focus convergence. It closes restored baseline Finder windows and explicitly returns keyboard ownership to an empty desktop before typing the volume name; without this step, restored Installer or Help windows can consume type-to-select even while the ATA slave is mounted and active.

After launch, the harness requests nonce-fresh UIDUMPs instead of sleeping blindly. Any visible front modal is persisted as `post-launch-modal.uidump.json`, a rendered `post-launch-modal.uidump.txt`, and a VNC screenshot before lifecycle input. The modal is attributed to the probe only when the latest independent `[APP]` receipt names `FileMappingProbe` with `modal=1`. An attributed modal is acknowledged with ordinary Return input solely so the guest can be shut down cleanly; the run remains `FAIL` and never treats that acknowledgement as probe completion. An unattributed modal is `INCONCLUSIVE` and receives no shutdown-dialog input. The next run's actual dialog text is therefore available in the rendered UIDUMP and its live-item fields in the JSON, with the screenshot as a pixel-level cross-check.

The result remains `INCONCLUSIVE` unless the private system reaches an authenticated Mac OS 9.2.1 Finder, the stopped-disk `FMAP1` receipt parses as `PASS` with `Gestalt('vm  ')=0x3f`, one complete stable `FILE-MAPPING-GESTALT` terminal independently reports exact VM attributes `0x3f`, and authentic Cuda power-down plus completed telemetry are present. `FMAP1` remains the sole File Mapping API authority; the emulator terminal is only an independent VM-state receipt. The wrapper subprocess inherits no undeclared `NS_*` experiment variables: all intended guest overlays are explicit in the command. A failed API call is `FAIL`; missing liveness, media, VNC, receipt, or observer evidence is `INCONCLUSIVE`.

## Virtual Memory calibration arm

The acceptance medium must first enable Virtual Memory onto the writable secondary while leaving the system primary locked. The shipped 9.2.2 Memory helpers deliberately pin a different DITL and cannot authorize 9.2.1 clicks.

**VERIFIED:** neither the q314 system nor the provenance-matched Mac OS 9.2.1 installer ISO's live System is eligible for this calibration. Stopped-disk catalog inspection found only `AppleTalk` and `Startup Disk` in `:System Folder:Control Panels:` on both media; `Memory` is absent. The ISO instead carries the authentic installer payload at `:Software Installers:System Software:Mac OS 9.2.1:Installation Tome`. The observed Startup Disk launch was therefore not a type-selection or retry problem: Finder could not select a control panel that was not installed, and retrying the same directory cannot clear that prerequisite.

First perform an authentic fresh Mac OS 9.2.1 installation from the read-only provenance-matched ISO onto a fresh writable, ATA-driver-backed target of at least 2 GiB. Complete the installer and guest shutdown through the normal UI, then boot that target without the ISO and require both Finder and `[SYSV] osVersion=0x0921`. Before calibration is eligible, stopped-disk inspection must prove that `:System Folder:Control Panels:Memory` exists on the installed target. Do not supply a Memory control panel copied from 9.2.2; that would change both provenance and the DITL whose controls the calibration is meant to measure.

**VERIFIED provisioning frontier:** the native 9.2.1 journey initialized the private 2 GiB ATA target and authenticated the installer path through destination selection, Important Information, License, and the functionally modal Agree/Disagree decision. A bounded run issued one typed Agree click with no retry, but retained only the unchanged decision dialog; guest consumption is INCONCLUSIVE and no post-Agree/pre-Start state exists yet. No Start/Install action has been admitted, no installed target exists, and final acceptance remains open. Next, authenticate Agree delivery and retain the resulting page; only then calibrate and admit one semantic Start. Only a completed installer shutdown, ISO-free 9.2.1 Finder boot, and stopped proof of the authentic Memory control panel satisfy the prerequisite above.

Once that prerequisite exists, run one bounded, non-mutating calibration arm with the freshly installed system and the same private exchange-media path:

```sh
SYSTEM=/path/to/fresh-installed-macos-9.2.1-ata.dsk
python3 SheepShaver/tools/guest-file-mapping-probe/run_acceptance.py \
  --system "$SYSTEM" \
  --exchange /private/tmp/ns1151-fmap-exchange-driver/FileMappingProbe-grafted-ata.dsk \
  --volume FileMappingProbe --hfs-ordinal 2 --vm-calibrate \
  --system-volume "Mac OS 9.2.1" \
  --work /private/tmp/ns1151-vm921-calibration
```

This arm requires an installed 9.2.1 primary plus a driver-backed secondary of at least 384 MiB, navigates Finder to the installed 9.2.1 Memory panel, and retains raw UIDUMP, rendered text, pixels, and a complete live-control inventory. It clicks nothing and exits `INCONCLUSIVE` after authentic shutdown. The harness pins `HOME` to `<work>/nvram-home`; the later restart arm must reuse that exact owner together with the same private disks and prefs. After the fresh-install prerequisite is complete, the next implementation step is bounded by the calibration receipt: require one uniquely frame-derived Virtual Memory On/Off pair and writable-volume popup/menu, select `FileMappingProbe`, re-read pending On, Restart, require post-Restart On plus organic VM/provider observers, and only then launch the probe. No coordinate from the 9.2.2 DITL may be reused or guessed.

The bounded `--vm-enable --writable-installed-system` arm is a fail-closed lifecycle scaffold. On the runner's private clones it re-derives one unique live 9.2.1 On/Off pair and paging-volume popup. If that popup already names `FileMappingProbe`, no selection is needed. Otherwise `--menu-review-dir DIR` admits one narrowly bounded operator action: the runner authenticates the popup's current semantics and ControlRecord rectangle, moves to that derived origin, holds mouse button 1, captures an immutable exact frame, and publishes `paging-volume-menu-held-<nonce>.request.json`. The request is bound to the lease PID/start identity, fresh UIDUMP nonce/ticks, origin rectangle, frame filename, raw and normalized hashes, dimensions, and the sole admitted label `FileMappingProbe`. While the same button remains held, an operator inspects the sibling PNG and publishes the unique target row rectangle without replacing an existing response:

```sh
PYTHONPATH=SheepShaver/e2e python3 -m sse2e.q1a_review_handshake \
  DIR/paging-volume-menu-held-NONCE.request.json \
  DIR/paging-volume-menu-held-NONCE.response.json LEFT TOP RIGHT BOTTOM
```

The runner re-verifies the immutable request and frame, drags and releases within that same gesture, then requires a fresh nonce/tick UIDUMP whose live popup title is exactly `FileMappingProbe`. Missing, ambiguous, stale, replayed or timed-out review cancels at the authenticated origin and sends no selection; transport uncertainty is recorded as `UNKNOWN_IF_SENT`. It then requests On and independently confirms pending On in another fresh dump.

Restart remains an explicit prerequisite rather than a guessed coordinate. Retained 9.2.1 UIDUMPs publish Special -> Restart with no command-key binding. The new menu inventory's `menuLeft` is only a title left edge, while `MenuInfo.menuWidth/menuHeight` describe dropped content; neither authenticates the title's right edge. Until UIDUMP publishes an exact `menuTitleRect` (or an equivalent semantic Restart action), the runner refuses before mouseDown even when a review directory is supplied. No 9.2.2 index or coordinate may enter this path. Once that prerequisite exists, the same held-frame protocol already admits only the unique label `Restart` and still requires an organic CUDA RESET before success.
