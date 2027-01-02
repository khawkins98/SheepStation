# SheepStation OS 9.3 guest installer and setup checks

[Issue #409](https://github.com/khawkins98/SheepStation/issues/409) asks how to simplify a new Mac.
PR #424 tested a single installation session with a companion disc while leaving the shipping
wizard unchanged. That historical experiment and its results are retained below. The in-tree
wizard and Library now integrate the two-disc journey for future Beta 2 work under #409.
Downloadable v1.0.0-rc.5 still uses the earlier offline Library upgrade. The guest payload
remains named Beta 1. See the [current setup guide](../../SheepStation/README.md#os-93-setup-in-development-for-beta-2).

## Current integration contract

New Mac first asks whether to install on a new disk or use an existing system disk.
The next screen offers OS 9.3 for a fresh disk or an upgrade on a copied import. An eligible stopped Enhanced 9.2.2 Mac can
update its owned disk after a named-target, one-way confirmation. The user manages backups.
There is no required automatic disk copy, restore point, uninstaller or earlier-beta migration.
The universal Apple CD is required even for an existing disk because it supplies the active
System Folder while the target is inactive. The companion stays read-only and the guest is the
only writer during setup. Use native PRAM, 256 MB, automatic v02.28 ROM and Apple OpenGL.

For a fresh disk, finish Apple's installer with Quit. For an existing 9.2.2 disk, skip it.
Insert the unified **SheepStation** CD (volume name `"SheepStation"`), open **SheepStation Setup**
(or `:OS Upgrades:Install SheepStation OS` directly), and optionally include pure file-based Guest
Tools (`SheepStation Pointer`, `SheepStation Hibernate`, `SheepStation Webcam`,
`SheepStation Settings`, `SheepStation Dock`) so the first hard-disk boot already has them active
without a second Restart. Retain both discs through Restart. After hard-disk Finder is confirmed,
the app detaches the companion and asks Mac OS to eject the original Apple CD. If the CD stays on
the desktop, close any files on it and eject it in Finder. Normal shutdown permits Library
verification of `:System Folder:Preferences:SheepStation OS Receipt` and installed payloads before
reporting OS 9.3. Interrupted setup can continue or retry with the same CD. Preserve files and
resolve conflicts before retrying. Partial installation must not count as success. Faithful Macs opt
out of the OS upgrade prompts, companion writes, and OS 9.3 receipt; `Install SheepStation OS`
queries `[SHEEPSTATION-SETTINGS]capability` and refuses with zero disk writes.

## Testing the integrated journey

The app stages a private copy of the verified unified `"SheepStation"` disc for the session. The
release builder, bundle audit, and `upgrade_disc.rs` require the installer's `'SS93'` resource 128
to contain `SHEEPSTATION-OS-RECEIPT/1`. This excludes older proof-of-concept and `SS93-v1`
installers. The guest publishes `:System Folder:Preferences:SheepStation OS Receipt`
(`SHEEPSTATION-OS-RECEIPT/1`, `'TEXT'`/`'SSOS'`, recording `OS=9.3`, `APP=0|1`, and
`GT_PREINSTALLED=0|1`) only after flushing the selected files. The host checks that receipt and both
forks of every selected payload on the clean HFS+ volume before recording the OS version. An
interrupted attempt cannot reuse an old OS receipt, and legacy Beta 1 files without the receipt are
not migrated. Disk backups and duplicates retain the unverified state, even if a later attempt on
the original Mac succeeded. Saved sessions cannot carry this state. Save Session and Suspend require
a completed setup or a return to a clean disk backup. This also applies to the automatic snapshot at
the start of a New Classic session. Shared Folders and Work Disks are unavailable until the installer
has released the drives. At launch and teardown the app clears stale session disc references left by
Guest Tools or Guest Services. A user-selected CD stays parked for the next normal launch.

The system disk remains on ATA unit 0. Only cold entry into two-disc setup forces the
Apple CD on unit 1. Guest Restart follows Startup Disk. The app requires a redirect to
the correct hard-disk partition, followed by the expected system version and desktop.
Both discs report 9.2.2, so the emulator also asks the guest File Manager which volume
holds the running System file. Only drive 8 on that same Restart confirms the hard disk.
The host can then request ejection, which checks the running volume again. For an empty
disk initialized by Drive Setup, the first confirmed hard-disk boot supplies the
partition number. The stopped disk must agree.

Use a UI-test app build and a new private evidence directory for each run. The acceptance
launcher uses the app's create, launch and profile commands. It has no graphical event loop,
so the test explicitly detaches the observed companion through the volume service. Test
the automatic detach separately in the graphical app.

```sh
SheepShaver/tools/core/ns-host-lease shared --purpose "two-disc install" -- \
  SheepShaver/e2e/.venv/bin/python -u SheepShaver/e2e/run_os93_setup.py \
  --package-binary "$ui_test_binary" --emulator SheepShaver/src/Unix/SheepShaver \
  --iso "$iso" --disc "$companion" --out "$evidence"
```

Add `--existing "$stopped_image"` to exercise a copied import. Use `--cancel-first` to
cancel and reopen the installer, `--without-app` to verify an OS-only receipt, and
`--shared-folder` to check that the saved folder survives. The `--display` choices are
`sheepstation`, `default` and `rage128`. The separate engine runner checks cold starts
with an empty and an occupied optical drive.

For the unified 16 MiB `"SheepStation"` CD (Stage 2 Scenarios 1-4: Enhanced two-disc with optional
file-based Guest Tools pre-install, Faithful ATAPI control, occupied-ATAPI `.Disk` fallback +
Suspend refusal, and locked CD boot guard), invoke `SheepShaver/e2e/run_unified_cd_stage2.py`
once per `--scenario` (`scenario1-enhanced-two-disc`, `scenario2-faithful-atapi-control`,
`scenario3-occupied-atapi-disk-fallback`, or `scenario4-locked-cd-boot-guard`):

```sh
SheepShaver/tools/core/ns-host-lease shared --purpose "unified cd stage2" -- \
  SheepShaver/e2e/.venv/bin/python -u SheepShaver/e2e/run_unified_cd_stage2.py \
  --scenario scenario1-enhanced-two-disc --gt-preinstall \
  --package-binary "$ui_test_binary" \
  --emulator SheepShaver/src/Unix/SheepShaver \
  --iso "$iso" --disc "$unified_disc_bundle" --out "$evidence"
```

Pass `--existing <stopped-922-disk>` for `scenario2-faithful-atapi-control` and
`scenario3-occupied-atapi-disk-fallback` (optional for `scenario1-enhanced-two-disc`), and
`--gt-preinstall` for `scenario1-enhanced-two-disc` (the runner also enables `--gt-preinstall`
when invoking `run_os93_setup.py`).

**VERIFIED** on 2027-01-01/02 (`rom=v02.28`, `osVersion=0x0922`, `dserr=clean`, `shutdown=clean`;
unified bundle `disc_version=21`, `sheepstation-disc.img` SHA-256
`4e3c18b16e4bba53deac99ae6d38076170acc33f69554c17f61695f65e0ee25f`; evidence under
`/Users/Shared/macemu/dumps/434-stage1-2-20270101/stage2-run/`):

- **Scenario 1 (`scenario1-enhanced-two-disc`):** two-disc install with `--gt-preinstall` copied
  all 5 file-based Guest Tools (`pointer`, `hibernate`, `webcam`, `settings`, `dock`), took 1
  guest Restart (`resets=1`), wrote the frozen `SSOS` receipt, refused mid-setup snapshot
  (`"Finish 9.3 setup"`), and shut down cleanly.
- **Scenario 2 (`scenario2-faithful-atapi-control`):** Faithful Mac mounted the unified CD via
  ATAPI (`route=atapi`), showed Guest Tools only in `SheepStation Setup`, refused `:OS Upgrades:Install
  SheepStation OS` with zero OS 9.3 disk writes, and preserved exact `atapi0` media across
  Hibernate/Resume even after bumping the simulated bundle from `disc_version` `21` to `22`.
- **Scenario 3 (`scenario3-occupied-atapi-disk-fallback`):** with the Apple 9.2.2 CD in ATAPI
  slot 1 and a mounted Work Disk, `Insert SheepStation Disc` attached via transient read-only
  `.Disk` (`route=transient-disk`) and refused double-attach; `SheepStation Setup` reflected
  `NS_GS_FLAG_SHEEPSSL_EFFECTIVE=1`, Internet Explorer 5 rendered `http://10.0.2.2:4430/` with live
  CA fingerprints (`ie5_checked=verified`), `Set Time Zone` observed `TZ=Australia/Sydney`
  (`Host: GMT+11:00, DST on (AEDT)`), snapshots were refused both with Work+`.Disk` (`hle_disk_1`)
  and with standalone read-only `.Disk` (`hle_disk_0`), and Hibernate/Resume succeeded cleanly
  after detach (`dserr=clean`, `shutdown=clean`).
- **Scenario 4 (`scenario4-locked-cd-boot-guard`):** booting from the locked Apple 9.2.2 CD and
  running `Setup Pointer` hit the `gt_boot_volume_is_writable() == False` guard cleanly without
  `-44`/`-46` errors or guest faults (`dserr=clean`, `shutdown=clean`).

`SheepShaver/e2e/tests/test_unified_cd_stage2.py` also verifies the harness and evidence
contracts offline. Stage 3 (live hard-disk forward-only OS upgrades without the Apple 9.2.2 CD)
and Stage 4 (downloadable disc updates and Classic Finder layout polish) remain open / `UNMEASURED`.

### Stable disk placement on 2027-01-01

**VERIFIED** on the universal English 9.2.2 CD, v02.28 ROM, guest-controlled VM, 256 MiB,
native PRAM and SheepStation Display with companion SHA-256
`5a29a09f234e4b2cabf10d237e10a82bc6b5e3d76b785759b33e069de71b5884`.
The standalone runner installed onto a new 4 GiB disk, quit the Apple installer and ran
the companion. It recorded one guest Restart to `ata-disk@0:6`, clean shutdown and
two more clean hard-disk boots, first with an empty drive and then with the Apple CD.
The guest’s own completion record and all selected payloads matched after every stop.
A copied existing disk passed the same three launches in the layout experiment.

The packaged app’s acceptance commands used independent private Libraries. The test
driver removed the companion through the volume service. The earlier graphical run
below checked automatic removal.

| Private target | Result with stable disk placement |
|---|---|
| Fresh 4 GiB disk on SheepStation Display, Standard Display and ATI Rage 128 Pro | All three finished Apple’s copy with Quit, restarted once, launched SheepBatchImage and shut down cleanly. The installer patch check, six payload files and two host receipts passed on each display. |
| Copied 2 GiB 9.2.2 disk | Cancel and reopen worked. Leaving SheepBatchImage unchecked produced only the five-file OS receipt. The source hash stayed the same and the saved Shared Folder remained available. |
| Hard disk and CD both using partition 8 | A test-only copy of the 9.2.2 disk moved the HFS partition descriptor from entry 6 to 8, leaving volume data in place. The packaged import succeeded. The standalone runner observed the real firmware redirect to `ata-disk@0:8` on Restart and both cold launches. |
| Existing 9.2.2 Library disk | Stopping the emulator at the Restart dialog left setup incomplete with no host receipts. During retry on the same disk, the test moved the original bundle after staging. Setup succeeded. An independent check used the relocated catalog to verify all files and receipts. Both cold launches with the bundle unavailable preserved the installed state. |

A separate **interrupted copy** check used a test-only companion with a dialog
after the first successful 16 KiB write to a file fork with more data to copy. The
test confirmed the installer’s signature and dialog, then sent `SIGTERM` to that
private emulator before Restart. The Library reported `incomplete`, neither receipt
existed, the staged image was released and the import source hash was unchanged.
Retrying on the same disk with the normal companion above took one Restart.
All six files and both receipts matched after clean shutdown. Physical power loss,
quitting or updating the app during setup and suspend remain **UNMEASURED**.

The Faithful control created a Mac through the WebView, installed 9.2.2 and booted its
hard disk. The packaged WebView tour also checked the new and existing disk screens,
the Legacy ROM page and a real CD image up to Review. The tour simulates file selection.
The normal desktop build uses the native file chooser.

### Earlier integration results on 2027-01-01

The following runs predate stable ATA placement and installer protocol identification.

**VERIFIED** with the universal English 9.2.2 CD, v02.28 ROM, guest-controlled VM,
256 MiB and native PRAM. The UI-test app used private Libraries and the Beta 1 companion
with SHA-256 `6ccd5f96b7a88fdf0850f60650ba7643496e39f621645787e1986f70f516fd79`.
These are functional checks under load. They make no speed claim.

| Private target | Observations |
|---|---|
| Fresh 4 GiB disk on each of SheepStation Display, Standard Display and ATI Rage 128 Pro | Apple Quit, guest install, one Restart to the hard disk, 9.3 Apple menu, SheepBatchImage launch and clean shutdown. All three stopped targets matched the six selected files and both receipts. |
| Copied 2 GiB 9.2.2 disk on SheepStation Display | Cancel returned to Finder. Reopening and deselecting SheepBatchImage produced only the five-file OS receipt. The source hash and saved Shared Folder survived. |

A separate local exercise used the core Library setup command on an owned disk after a
normal 9.2.2 boot. Forcing the emulator to stop at the companion's Restart dialog left
`incomplete` with no receipts. Retrying on that same disk succeeded even after the test
moved its source bundle out of the way following staging. An independent stopped-disk
check against that bundle verified all six files and both receipts. With the bundle still
unavailable, the same Mac then cold-booted twice, first with an empty drive and again
with the Apple CD inserted. Both reached hard-disk Finder, retained the receipts and
shut down cleanly.

Separate packaged WebView checks used a simulated picker with the real Apple CD image.
New Mac created a stopped Enhanced Mac with setup pending and a single **Continue Setup**
action. The Faithful control had no setup state. The Library check cancelled the CD picker
and named-disk confirmation before writes, then checked an installed badge on a synthetic
disk.

A local WebDriver run followed **Create** and **Continue Setup** into a real guest on
SheepStation Display. It used the UI-test app's SDL3 input, guest window observations and
an isolated 4 GiB disk. Apple's installer returned to Finder on Quit. The 9.3 installer
then restarted the same Mac into hard-disk Finder. The app moved to `checking` and
detached the companion automatically. The engine recorded removal of the exact staged,
read-only image on drive 1 after the second Finder. The test sent no detach request.
Finder ejected the Apple CD and launched SheepBatchImage. After normal shutdown the
Library displayed OS 9.3 Beta 1, all six files and both receipts matched, and the staged
image was gone.

The first WebView run through shutdown lacked a CD-phase guest error sample.
The repeat with `NS_UI_AUTH=1` recorded clean guest error readings in both boots.
With the desktop locked, a file-only wait expired after 135 seconds in `checking`.
When WebDriver next read the Library, it showed the installed badge. A separate
stopped-disk check then confirmed the six files and both receipts. The Library's
running-status poll collects the child exit that triggers verification. The final
WebDriver run watched the Library during shutdown in parallel with the file checks.
It passed from New Mac through the installed badge, including both boot health checks,
one guest Restart, one guest power-down and the installer patch check.

**Open reliability question.** A separate standalone Rage 128 run finished the Apple
copy and quit, but failed the installer patch check with `status=page-cut` and 15 of 17
words matched. The successful app run reported `status=applied`. Neither result establishes
a display-specific cause. The first Standard Display run also exposed a test race after
quitting SheepBatchImage. Finder briefly kept a hidden record for the window it had just
closed. The rerun passed with a bounded wait that still requires the desktop alone.

**UNMEASURED** in these runs are visible Console presentation on the locked desktop
and a live power interruption during a file copy. The forced stop
above occurred after the installer had published the files. The following sections
describe the historical #424 trial.

## What the proof of concept user does

Use a disposable disk for this trial. **There is no 9.3 uninstaller.** If you want the
option to return to 9.2.2, shut down the Mac and back up its disk before installing.
To go back, restore that backup.

1. Start the Mac from the universal Mac OS 9.2.2 CD with **SheepStation 9.3** already mounted.
   In Mac OS Install, install on **Macintosh HD** and choose **Quit** at the completion dialog.
   For an existing 9.2.2 installation, skip Mac OS Install.
2. Open **SheepStation 9.3** and double-click **Install SheepStation OS 9.3**. Check the target
   name, choose the optional app and desktop picture, and click **Install**.
3. Choose **Restart**. The first boot of the hard disk already has the 9.3 startup screen.
   Mac OS Setup Assistant can still appear on a new installation.
4. Remove both discs at the hard-disk desktop. The Apple CD supplies the live System Folder until
   Restart. The test removes the read-only companion through SheepStation's volume service and
   ejects the Apple CD through Finder.

There is no intermediate hard-disk boot, return to the Mac library, or host-side package write.
Mac OS continues to report 9.2.2. SheepStation OS 9.3 Beta 1 adds files and desktop integration.

## Reproduce the experiment

Use a [configured checkout](../GETTING-STARTED.md#configure-and-build), the e2e Python environment,
Docker, hfsutils, Pillow, and your own [universal installer](../INSTALLER-MEDIA.md). The builder
resolves the pinned SheepBatchImage binary as usual. Pass `--sheepbatchimage-bin PATH` if needed.
Keep the output directory outside the checkout, on APFS, with no whitespace in its path.

The following test drives Apple's normal installer UI, **including Agree**. Run it only for media
whose terms you accept. The test uses an isolated 4 GiB disk and a private native NVRAM device.
No guest volume is mounted on the host.

```sh
SheepShaver/tools/sheep doctor
make -C SheepShaver build-ss nvram-creator
out=$(mktemp -d "${TMPDIR:-/tmp}/os93-proof.XXXXXX")
iso="$HOME/Downloads/macos-922-uni.iso"
make -C SheepShaver guest-tools-launcher
SheepShaver/tools/os93-installer/build.sh "$out/ppc"
python3 SheepShaver/tools/core/make-guest-tools-disc.py --release-bundle --with-os93 \
    --artifact-dir SheepShaver/build/guest-tools/launcher \
    --bundle-dir "$out/companion" \
    --guest-installer "$out/ppc/InstallOS93.bin"
SheepShaver/tools/core/ns-host-lease shared --purpose "OS 9.3 companion" -- \
    SheepShaver/e2e/.venv/bin/python -u SheepShaver/e2e/run_os93_guest_install.py \
    --iso "$iso" --disc "$out/companion" --out "$out/new-mac"
```

(`build-upgrade-disc.py` was retired when Stage 1 of `#434` consolidated upgrade disc assembly into
`make-guest-tools-disc.py --release-bundle --with-os93`.)

For the existing-disk case use a new output directory and add `--existing PATH` to the last command.
Use a stopped, single-volume system disk. The runner clones it before boot. Record load for functional
runs per the [maintainer runbook](MAINTAINER-RUNBOOK.md#load-recording-and-ns-loadgatesh).

## What the experiment checks

- The [PowerPC application](../../SheepShaver/tools/os93-installer/install.c) requires the read-only
  universal CD as startup disk, a separate read-only companion and one writable ATA target on drive 8.
  It checks the blessed System Folder, Finder, Mac OS ROM and the destination System file's own
  version resource. This bounds the experiment to the English layout and the test machine topology.
- All selected destinations are checked before copying. The installer reads both forks back before
  publishing staged files under their full HFS+ names. It refuses collisions and attempts to remove
  its own partial copies on errors. The optional desktop setting uses a new Alias Manager alias and
  preference file only on an apparently stock desktop.
- StartLib selects and reads back the hard disk. Finder receives the Restart Apple event. If the
  startup choice fails, the application directs the user to the Startup Disk control panel.
- The original [runner](../../SheepShaver/e2e/run_os93_guest_install.py) required a CD desktop, one guest
  reset in the same process, retained NVRAM ownership and an Open Firmware switch to ATA unit 1,
  partition 6. It verified the new Finder and the Apple menu entry, handled Setup Assistant, ejected
  the media and waited for a guest powerdown. A separate cold start with only the hard disk on
  ATA unit 0 checked persistence and launched the installed SheepBatchImage.
- Each stopped disk is [read independently](../../SheepShaver/e2e/sse2e/os93_guest_receipt.py).
  The check requires a clean HFS+ unmount, three system files and exact catalog paths, fork sizes,
  SHA-256 digests, file types and creators. See `install/` and `cold/` for `boot-proof.json`,
  `files.json`, logs and guest screenshots. The second launch is a test of persistence.

## Results on 2026-12-31

The test build on `610b15868` used the universal English CD, v02.28 ROM, 256 MiB,
guest-controlled VM, native NVRAM and SheepStation Display with acceleration on.
The companion image SHA-256 was
`8b92bf2ae590b67d1ee446154e8be311864487f8c9ebe1f1fc1af4293cfd128a`.
These are functional results with host load recorded. They make no timing claim.

| Private target | Installation session | Separate cold start |
|---|---|---|
| Blank 4 GiB Macintosh HD | Apple installer completed, 9.3 installed before the first restart, one reset to hard disk, Setup Assistant dismissed, both discs removed | Finder and installed SheepBatchImage opened with both discs absent |
| Clone of the clean 2 GiB 9.2.2 disk | Skipped Apple installer, one reset to hard disk, both discs removed | Finder and installed SheepBatchImage opened with both discs absent |

Both disk checks matched all six payloads after each shutdown. All four emulator launches
recorded one authentic powerdown each, clean DSErr observations and exit code 0. Additional
guest trials refused a blank disk, returned to Finder on Cancel, and refused an existing
StartupScreen without changing any of the six installed files or their catalog IDs.

## Limits

These limits describe the historical proof of concept.

The test launcher presents the companion through the read-only virtual disk driver. The Apple CD
occupies the only ATAPI drive. Startup media cleanup is separate from the guest application.
The guest installer targets the fixed Beta 1 file set. The test checks the disc against its local
build catalog. There is no guest signature verification, host-side upgrade receipt, restore point,
power-loss recovery, or automatic installation of the separate Guest Tools package.

For Beta 2, the user manages any backup. The test runner clones existing disks to isolate each
trial. The current integration contract above requires a backup explanation before writing, interrupted
install handling and Library recognition of a verified installation.

The successful trials used 800 x 600. On the earlier Rage 128 configuration at `22c0ab8f9`,
two blank-disk trials stopped at the Apple driver update. Both reported
`[INSTALL-PSN-FIX]` with `status=page-cut` and 15 of 17 words matched. See
[installer diagnostics](../../SheepShaver/docs/DIAGNOSTICS.md#installer-psn-publish-ns_nw_installer_psn_fix-3245).
These observations do not establish that the display adapter caused the stall.
