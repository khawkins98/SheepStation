# SheepStation

> **Status:** Active · **Created:** 2026-06-05
> **Why this doc exists:** User guide for the SheepStation macOS desktop app (Tauri v2 launcher and VM manager for the [SheepStation engine](../README.md)). Building, packaging, testing and internals are in [`DEVELOPMENT.md`](DEVELOPMENT.md).

SheepStation targets **Mac OS 9.2.2 on Apple Silicon** with thin emulation, guest execution
optimizations, and **SheepStation Display** graphics (with optional Hosted OpenGL Preview). Older Classic Mac OS releases remain available
but are [softly deprecated and less tested](../docs/newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy).
For broad compatibility through a conventional full-machine model, consider
[QEMU](https://www.qemu.org/docs/master/system/ppc/powermac.html).

See the [release notes](../docs/RELEASE-NOTES.md) for changes and known issues.
The app never includes Apple ROMs or Mac OS media; you supply your own Mac OS 9.2.2 installer.
For quick answers (also readable offline inside the app via **Help → SheepStation Help**), see the
[FAQ](../docs/FAQ.md).

**Jump to:** [Install and open](#install-and-open-the-app) · [Create your first VM](#create-your-first-vm) ·
[Guest Tools](#guest-tools) · [Automation (MCP)](#automation-mcp) · [UnClassic (Linux apps)](#unclassic-debian-13-linux-apps) ·
[Files, snapshots & windows](#files-settings-and-recovery) · [Sound, mic & camera](#sound-microphone-camera-and-startup-chime) ·
[Networking & SheepSSL](#networking-and-appletalk) · [Common remedies](#common-remedies)

## Install and open the app

Download the file ending in `-macos-arm64.zip` from [SheepStation releases](https://github.com/khawkins98/SheepStation/releases?q=SheepStation+v1),
unzip it and move **SheepStation.app** to Applications.

A release app carries its own emulator engine and libraries, so it needs no source
checkout or Homebrew. It is arm64-only and needs macOS 26.2 or later (see the
[release notes](../docs/RELEASE-NOTES.md#what-works)). To build the app yourself, see
[`DEVELOPMENT.md`](DEVELOPMENT.md).

### Opening a downloaded release app (Gatekeeper)

Release builds are signed ad hoc, not notarised. A build runs on the machine that built it, whereas
a downloaded copy is quarantined and refused on first double-click with **"SheepStation.app" Not
Opened**: *"Apple could not verify "SheepStation.app" is free of malware that may harm your Mac or
compromise your privacy."* The only buttons are **Done** and **Move to Trash** (**Move to Bin** in
British English); there is no **Open**.

1. Click **Done**.
2. Open **System Settings → Privacy & Security**, scroll to the SheepStation message, and click
   **Open Anyway**.
3. Confirm the second prompt if shown, and authenticate with your password or Touch ID.

macOS remembers the choice for later launches, and asks again after each update (macOS 15 and later
removed the older Control-click → **Open** bypass). Terminal alternative for the whole bundle:

```bash
xattr -dr com.apple.quarantine /Applications/SheepStation.app
```

Use either only on a copy from this project's releases. Developer ID signing and notarisation require
Apple Developer credentials and hardened-runtime JIT entitlements and are deferred for pre-releases.

### The local network question

The first time a Mac starts from its own disk, macOS asks **Allow "SheepStation Machine" to find
devices on local networks?** Mac OS 9 pauses until you answer, and starts with either answer. See the
[FAQ](../docs/FAQ.md#macos-asks-about-devices-on-local-networks-what-should-i-choose).

### Upgrading from SiliconSheep

**Renamed from SiliconSheep.** There is no automatic data migration. If you ran an
earlier alpha, quit it before the first SheepStation launch and move both folders, then leave a
compatibility symlink behind each one. Existing Macs store absolute paths (`disk_paths`,
`system_disk` and `rom_path` in `VMs/vms.json`, and the `rom` line in each Mac's `prefs`) that still
name the old folders.

First check that the new folders do not exist yet. If
`~/Library/Application Support/SheepStation` or `~/Library/Caches/SheepStation` is already there
(an earlier SheepStation launch or a test run can create it), `mv` would put the old folder
*inside* it instead of renaming it. Run `ls -d ~/Library/Application\ Support/SheepStation
~/Library/Caches/SheepStation`. If either exists, look at what it holds and move or remove it
before you continue.

```sh
cd ~/Library/Application\ Support && mv SiliconSheep SheepStation && ln -s SheepStation SiliconSheep
cd ~/Library/Caches && mv SiliconSheep SheepStation && ln -s SheepStation SiliconSheep
```

Instead of the symlinks, you can rewrite those paths in `vms.json` and in every `prefs` file.

### Emulator engine

**SheepStation → Settings… → Emulator engine** shows the active engine's path and source; **Use
Built-in Engine** clears an override over a release app's built-in binary. An engine that is not a
recognisable SheepStation build still runs, but shows an **Unverified** badge and warnings in the
library banner, Settings, and picker. For a quarantined `SheepShaver` binary, SheepStation offers
**Clear Quarantine** before launch. How the engine is chosen and checked:
[Engine selection and the engine marker](DEVELOPMENT.md#engine-selection-and-the-engine-marker).

In the same **SheepStation → Settings…** (`Cmd+,`) window, **UnClassic Linux Runtime** downloads,
verifies (SHA-256), or removes the optional Debian 13 ARM64 Linux runtime bundle
([see UnClassic](#unclassic-debian-13-linux-apps)).

## Create your first VM

### OS 9.3 setup in development for Beta 2

The in-tree setup flow for [#409](https://github.com/khawkins98/SheepStation/issues/409)
targets a future Beta 2 release. The guest payload is still named **OS 9.3 Beta 1**.
The downloadable **v1.0.0-rc.5** uses the earlier Library upgrade wizard after a
successful 9.2.2 hard-disk boot and shutdown. It does not include this two-disc setup flow.

Before updating an existing disk, back it up yourself if you want to return to 9.2.2.
This one-way install has no uninstall option or automatic restore point. The confirmation
names the target Mac and lets you cancel before changes. To return to 9.2.2 later, restore
your own backup.

Open **New Mac…**. On **How would you like to create your Mac?**, choose the disk type and
click **Continue**. The second page offers OS 9.3 by default.

| First page | Second page | To set up OS 9.3 | For Mac OS 9.2.2 alone |
|---|---|---|---|
| **Install Mac OS on a new Mac** (default) | **What would you like to install?** | **SheepStation OS 9.3 (Recommended)** | **Classic Mac OS 9.2.2 (Faithful)** |
| **Use an existing Mac OS system disk** | **How would you like to use your disk?** | **Upgrade a copy to SheepStation OS 9.3** | **Keep Mac OS 9.2.2 (Faithful)** |

Both paths also offer **Older Mac OS versions (Legacy)**. For these systems, read the
[Old World disk precautions](#mac-os-922-and-older-systems) before you continue.

For OS 9.3, click **Continue** and supply your universal Apple Mac OS 9.2.2 CD image.
For an existing disk, select the [system disk image](#import-an-existing-mac-os-922-system-disk)
as well. SheepStation upgrades a copy and leaves the original untouched. Name your Mac.
On **Review Your Mac**, the OS 9.3 choice appears as **SheepStation OS 9.3 (Enhanced)**.

To update an eligible **Enhanced** Mac already in the Library, shut it down and click
**Choose CD & Set Up…**. Supply the same universal CD. This updates the Mac's own 9.2.2 disk
in place.

Use a clean Mac OS Extended (HFS+) target. Keep **256 MB** memory, the automatic **v02.28 ROM**,
**Remember PRAM settings** on and **Apple OpenGL**. Shared Folders and Work Disks stay
disconnected during setup and keep their saved settings for normal boots.

1. Click **Create & Start** for a new Mac or **Prepare & Start** in the Library confirmation.
   The Mac starts from the universal Apple CD with the read-only **SheepStation 9.3** companion
   alongside it. The CD supplies the running System Folder while the hard disk is updated.
2. For a fresh disk, run **Mac OS Install** and choose **Quit** when it finishes.
   For an existing 9.2.2 disk, skip Apple's installer.
3. Open **Install SheepStation OS 9.3** on the companion. Confirm the hard disk and options,
   then choose **Install** and **Restart**. Keep both discs attached through Restart.
4. Once Finder starts from the hard disk, SheepStation ejects both discs automatically.
   If the Apple CD stays on the desktop, close any files on it and eject it in Finder.
   Apple's Setup Assistant can still appear on a new Mac.
5. Shut down normally. The Library verifies the installed additions before showing OS 9.3.
   Mac OS itself continues to report its 9.2.2 base version. An incomplete install is not success.

After an early restart or interrupted setup, shut down the Mac and use the Library's
**Continue Setup** or **Retry with CD…** action with the same universal CD. During CD setup,
both discs are reattached. If the companion reports a conflict, preserve your files and resolve
it before retrying. Keep your backup until installation has been verified. To save a
session or suspend a Mac with an unfinished installation, first finish setup in
Enhanced mode or restore a disk backup from before setup.

**Guest Tools** remain a separate optional installation. The
[guest installer notes](../docs/dev/OS93-GUEST-INSTALLER.md) retain the earlier proof of
concept and its measured limits.

### Mac OS 9.2.2 and older systems

In the Beta 2 assistant, either **Faithful** option skips the OS 9.3 prompts, companion and
upgrade. A [fresh install](#install-mac-os-922-on-a-new-disk) needs the Apple CD.
[Importing a 9.2.2 disk](#import-an-existing-mac-os-922-system-disk) with **Keep Mac OS 9.2.2
(Faithful)** starts from a verified copy without a CD.

In downloadable **v1.0.0-rc.5**, **Select a Setup Method** puts the OS and disk choices on
one page. Choose **Classic Mac OS 9.2.2 (Faithful / RC4 experience)** for 9.2.2 alone.
For OS 9.3, keep **SheepStation OS 9.3 (Recommended)**, start Mac OS 9.2.2 from its hard
disk to Finder, shut down normally and choose **Install OS 9.3 Beta 1 Upgrade…** in the Library.

Default 9.2.2 settings: **SheepStation Display** graphics (**Mac Settings → Display**; 2D
QuickDraw acceleration on, optional **Hosted OpenGL Preview** via Guest Tools, and deprecated
**Standard Display**, **ATI Rage 128 Pro**, and **Radeon R100** options available manually in Display
settings) and **Virtual Memory** (**Mac Settings → Mac
Memory**; locked while running), shown as **Follow Mac OS** on **Review Your Mac**:

- **Follow Mac OS** (default): uses Mac OS's Memory control panel setting (starts VM on Mac OS
  9.2.2's own ROM and Coherent Memory at **128, 256, 512, or 768 MB**; stays off at **64 MB**, at
  **1024 MB** matching real 1 GB Power Macs, under New Classic, or with another ROM).
- **On**: lets Mac OS's Memory control panel turn it on outside the default setup too (unavailable at
  64 MB and 1024 MB).
- **Off**: keeps Virtual Memory off even if Mac OS asks for it.

New World Macs support **64, 128, 256, 512, 768, or 1024 MB** of RAM in **Mac Settings → Mac
Memory** (the Setup Assistant starts new Macs at `256 MB`, and the in-guest **SheepStation
Settings** slider stops at `512 MB`, so pick `768 MB` or `1024 MB` in host **Mac Settings**).
Virtual Memory uses ~11% more host instructions (measured). The choice lives in `vms.json`
(`guest_virtual_memory`: absent = Follow Mac OS, `true` = On, `false` = Off), so **Duplicate**
carries it and Diagnostics reports it. Earlier builds stored Off as an absent key (those Macs now
follow Mac OS); values saved in earlier per-Mac storage migrate into the manifest on first load.

Mac generation (New World vs Old World, shown in **Mac Settings → Mac Name**) is fixed at creation
because it sets the ROM, media ownership, and launch path; create a separate Mac for the other
generation.

- For **System 7.5 through Mac OS 9.0.4** (Old World, less tested), choose **Older Mac OS
  versions (Legacy)** on the second page in Beta 2. Supply a compatible Power Macintosh ROM on
  **Macintosh ROM File**. On **Choose a Disk Image**, a new disk requires an install CD.
  With an existing disk, Mac OS writes directly to the image you select. Back it up first.
  Use **Change…** to revisit the disk choice. In RC5 choose **Older Classic Mac OS 8.6 / 9.0
  (Legacy / Advanced)** and pick the disk type after choosing the ROM.
  For Mac OS 8.6, use a copy of your existing startup disk
  and choose **Mac OS 8.6** under **Target Mac OS Version** on **Select a Mac Name**. Check the
  preset on **Review Your Mac** and click **Create & Start**. In Finder, open **Apple menu →
  About This Computer** to confirm which system actually started.
- For a **New World** installation, SheepStation reads the ROM from the Mac OS 9.2.2
  installer. The supported pairing uses universal 9.2.2, its own v02.28 ROM and Follow Mac OS
  Virtual Memory. The optional ROM override is for other, less tested pairings. Leave it off
  for OS 9.3 setup.

### Existing NewWorld VMs

Earlier-release VMs keep their bootable HFS/APM source or combined-disk topology without disk
reinterpretation; ROM selection becomes automatic unless overridden (see
[ROM selection](#automatic-newworld-rom-selection)). Existing Macs, clones, and imports keep their
configured adapter (never silently migrated to **SheepStation Display**); only pre-`policy_version=1`
legacy profiles migrate once to ATI Rage 128 Pro with Follow Window Size off unless experimental R100
was already selected. Raw `sheep boot` CLI `newworld-native-product-v0228` defaults are unchanged.

### Import an existing Mac OS 9.2.2 system disk

1. Choose **New Mac… → Use an existing Mac OS system disk**. In Beta 2, click **Continue**,
   then **Keep Mac OS 9.2.2 (Faithful)** to start without a CD or **Upgrade a copy to
   SheepStation OS 9.3** to [run the companion](#os-93-setup-in-development-for-beta-2).
   On **Choose an Existing System Disk**, select the disk image. The Beta 2 upgrade also
   asks for the universal Mac OS 9.2.2 CD image.
2. SheepStation accepts only writable ATA/APM images with `Apple_Driver_ATA` and a bootable
   `Apple_HFS` partition (optical images, bare HFS volumes, locked installer masters, and malformed
   maps are refused).
3. Review logical size, filesystem allocation, host free space, worst-case full-copy cost, and the
   256 MiB safety reserve (prefers APFS copy-on-write clone; prompts before full-copy fallback and
   warns at 20 GiB+).
4. SheepStation hashes the source, stages/validates `system.dsk` inside the new `.sheepvm`,
   re-verifies the source, and publishes the manifest. The source file stays outside the VM and is
   never attached.
5. Start the Mac. For Beta 2 OS 9.3 setup, boot from the Apple CD and skip Apple's installer.
   Import stays provisional until Mac OS 9.2.2 reaches Finder on the managed copy. Guest
   Restart, backup, restore and writes use only that copy.

### Install Mac OS 9.2.2 on a new disk

Follow these steps for downloadable RC5 or a Beta 2 **Faithful** install. For Beta 2 OS 9.3,
follow the [two-disc instructions](#os-93-setup-in-development-for-beta-2) instead.

1. Open **New Mac…**. In RC5 choose **Install Mac OS onto a new Mac**. In Beta 2 choose
   **Install Mac OS on a new Mac**, click **Continue** and select **Classic Mac OS 9.2.2
   (Faithful)**. Select your universal Mac OS 9.2.2 installer image on **Choose Your Mac OS
   Installer**.
2. Pick **Disk size** (2–32 GiB, default 4 GiB; sparse file). SheepStation checks host free space
   before creating the VM, then attaches the ISO as read-only native optical media.
3. If prompted, initialize the disk in **Utilities → Drive Setup**, run **Install Mac OS**, and
   finish Setup (click **Continue** if the in-app Help driver-update notice appears).
4. Choose **Special → Shut Down** inside Mac OS, then in SheepStation choose **Eject Installer
   CD…** (or **Actions → Finish Installation…** / **Machine → Finish Installation…**). To set up
   Guest Tools on this startup, select **Start Guest Tools setup when Finder opens** if offered.
   Choose **Eject CD & Start Mac**.
5. Mac OS 9.2.2 boots from its new disk and shows **Installation complete** at the Finder desktop.
   To repair later, choose **Machine → Boot Installer Again** in SheepStation's menu bar or open
   **Mac Settings → Storage & Recovery → Use Installer Next Time…** (use **Choose Another
   Installer…** or **Choose Installer for Next Start…** if the ISO moved).

Localized Mac OS 9.2.2 installer discs (including Japanese Shift-JIS and Traditional Chinese Big5
volumes) are also accepted automatically.

**A ~10-second pause at "Updating Apple hard disk drivers" is normal.** Apple's installer has a
timing bug triggered by fast emulated Macs (over half of installs on a fast, idle host; rare on slow
or busy ones) that otherwise hangs indefinitely. The emulator patches English installers as they load,
so the installer resumes after its own 10-second timer expires:

- **Tested:** universal Mac OS 9.2.2 installer.
- **Recognised, untested:** US Mac OS 9.0.4, 9.1, and 9.2.1 installers (identical code).
- **Localized / machine-specific installers:** accepted for installation, but the automatic driver-update
  patch does not apply — if installation pauses past one minute, use the manual workaround below.

If the message sticks past one minute, choose **Actions → Force Stop…** (or **Machine → Force
Stop…**), boot the installer CD again,
and on the final **Install Macintosh Software** screen open **Options…**, uncheck **Update Apple
Hard Disk Drivers**, click **OK**, and click **Start** (safe for SheepStation-prepared disks,
which already carry drivers; untested on user-initialized/imported disks).

SheepStation verifies the installed disk before marking installation complete; ejecting the
installer selects the system disk without modifying either image. The installer stays read-only
outside the bundle, while guest writes go to the bundle's `My Mac.dsk` (or `system.dsk` on earlier
Macs and imports), resolved via the manifest's `system_disk`. Use **Mac Settings → Storage & Recovery →
Back Up Now…** to back up (see [Back up and restore](#back-up-and-restore)), or **Machine → Show
Files in Finder** (or **Actions → Show Files**) to open the bundle. Backups live inside the VM bundle and are deleted with
it; restore transactionally through Recovery rather than copying over `system.dsk`.

### Use a disc after installation

Use **Devices → Optical Drive → Insert Optical Disc…** in the running Mac window (**Insert
Disc…** in SheepStation's menu bar or **Mac Settings → CD/DVD**) to attach a read-only disc image
through the normal ATAPI path (persisted across starts; separate from the repair-installer ISO and
writable `system.dsk`). To swap discs, quit any app running from the CD and select
the CD in Finder. Press **Command-Y** (Put Away) and wait for its icon to disappear and
the host drive to show empty. Then insert the next disc. When stopped, **Eject Disc**
clears the selection immediately.

Use **Force Eject** only for a stuck disc. Forcing out a mounted CD can leave a stale
desktop icon or cause a read error. If Mac OS asks to initialize a replacement CD,
choose **Eject**. Clear the old icon in Finder before trying again. If it persists,
shut down the Mac, clear the drive and start again.

If VM creation succeeds but launch fails, use **Retry Start** or
**Review Media**.

### Recommended applications

In **Finish Installation**, **Start without extras** is selected by default. Choose one disc
for this startup. You can insert another later after ejecting the first.

1. For a new Mac OS 9.2.2 installation with separate disks and Shared Folders disconnected,
   select **Choose recommended applications…**, then **Eject CD & Start Mac**.
2. When Finder opens, SheepStation downloads and verifies the disc if an Apps
   channel is configured. Otherwise, choose a trusted local `Sheep Updates.dsk`
   or the matching `Sheep Updates-<catalog hash>.dsk`. Cancel to skip.
   For a Mac that is already installed, open **Mac Settings → Guest Services**
   while it is running and choose **Download and Insert Sheep Apps**, when
   available, or **Insert Sheep Updates…** for a local file. Leave SheepDisk access off.
3. In Finder, open the read-only disc. Drag the entire **Sheep Updates** folder to the
   writable Mac OS desktop. Keep **SheepPkg** and **Packages** beside **Sheep Update**.
   For an upgrade, quit the apps and back up the entire existing folder. Replace
   **Sheep Update**, **SheepPkg**, **Packages** and **Previews** together in
   that folder. Preserve **Installed** and preferences. A separate copy has
   its own installation history.
4. Double-click **Sheep Update** in the writable copy. Click **Update Now**, review
   release notes, select applications and click **Install**. Use **Installed** to review
   the result. Quit disc applications and select the CD in Finder. Press **Command-Y**
   and wait for its icon to disappear. Reserve **Force Eject** for a stuck disc.

The catalog works offline. Only use local media you trust. The optional
[download channel](../docs/dev/STATION-DISK.md#private-full-disc-channel) checks the
entire disc against a configured SHA-256 digest on download and on each cached use.
The catalog hash in a filename covers only the catalog. No Apple software is included. See
[private disc checks and limits](../docs/dev/STATION-DISK.md#sheep-updates).

### Optional runtime installers for English Mac OS 9.2.2

Use a disposable Mac with separate disks and Shared Folders disconnected. Keep a backup
made while the Mac was shut down. If you need to make one first, choose **Start without
extras**, shut down in Finder and back up the Mac before continuing.

1. In **Finish Installation**, choose **Choose runtime installers…** and start the Mac.
   Alternatively, while running, use **Mac Settings → Guest Services → Insert Runtime
   Installers…** with an empty drive. SheepDisk access can stay off.
2. Confirm the guest runs **English Mac OS 9.2.2**. SheepStation cannot detect the
   language. Choose your trusted private **System Profile** or **Sheep Workshop** image.
   Cancel to skip. The disc goes into the read-only optical drive.
3. In Finder, open **SystemProfile** at the root of System Profile or under
   **System Updates** on Sheep Workshop. Choose **Check**. The Workshop app installer
   is independent of these updates.
4. **Update CarbonLib** replaces the supported CarbonLib 1.5 with 1.6.1 and keeps the
   original. **Restore CarbonLib** reverses only this change. If CarbonLib is missing,
   restore it before restarting.
5. Separately, **Open Installer** starts AppleScript 1.8.3 setup. Review Apple's license
   and destination yourself. Proceed only if you agree. Save your work before accepting
   a restart. After restarting, check **RuntimeLab** and **Identity** on the disc.
   Quit disc applications, select the CD in Finder and press **Command-Y**.
   Use Guest Services to force eject only if the disc is stuck.

SheepStation does not download or bundle these Apple files. Keep this disc private.
See [runtime media checks](../docs/dev/STATION-DISK.md#private-runtime-installers).

### UnClassic (Debian 13 Linux apps)

UnClassic lets you run modern Debian 13 ARM64 Linux applications (such as Firefox, Geany, and
Flathub apps) directly inside native Mac OS 9.2.2 windows on Apple silicon Macs. Linux starts
lazily on demand when you open a Linux app and shuts down automatically after idle inactivity.

- **Requirements:** Installed separate-disk **Mac OS 9.2.2** New World Mac with **Coherent Memory**,
  automatic `v02.28` ROM, and at least **128 MB** of Mac Memory (64 MB is refused while UnClassic
  is enabled). Only one UnClassic Mac may run at a time.
- **Setup:** Open **SheepStation → Settings… → UnClassic Linux Runtime** (`Cmd+,`) and click
  **Install Linux Runtime** to download and SHA-256-verify the optional `GPL-2.0-or-later` runtime
  bundle (~678 MiB / ~711 MB). Enable UnClassic in the Setup Assistant when creating a new Mac, or
  toggle it on or off while stopped in **Mac Settings → UnClassic** (turning UnClassic off preserves
  your files and app choices).
- **Backup and recovery for Linux files:** Removing or repairing UnClassic moves the previous
  runtime into a private `UnClassic Recovery …` folder inside
  `~/Library/Application Support/SheepStation/tools/` (a fresh install does not import those files
  automatically). To stop using UnClassic temporarily, shut down the Mac and turn off UnClassic in
  **Mac Settings → UnClassic** while leaving the runtime installed.
- **Software Center & shortcuts:** In Finder, open the **UnClassic** volume (type **UnClassic**
  on the desktop and press **Command-O**). Open **Software Center** to launch
  pre-installed Firefox and Geany, install and remove Flathub apps such as GIMP (Flathub changes
  require native macOS confirmation dialogs), or choose **File → Update Shortcuts** (`Cmd+U`) to
  refresh app shortcuts copied onto your Desktop or Startup Disk. Shortcuts copied onto your Startup
  Disk continue to launch UnClassic even when a CD/DVD or Exchange disk uses the second disk slot.
- **Second disk slot sharing:** When UnClassic is enabled and no CD/DVD, Exchange disk, or
  **Finish Installation** disc is attached, the `UnClassic` volume occupies device 1. Live
  **Insert Disc…**, **Insert Guest Tools**, and **Guest Services** disc inserts are unavailable
  while `UnClassic` is mounted in slot 1 (shut down and turn UnClassic off temporarily in
  **Mac Settings → UnClassic** to insert Guest Tools or Guest Services discs later).
- **File handoff, links, printing, and known limits:** Drag files onto a Linux app wrapper (`odoc`),
  hand off browser links (`GURL`), print via CUPS PDF into SheepStation's Prints folder, and use
  **Control-click** for context menus (Mac OS 9 has no native two-button right-click). Snapshots and
  suspend-to-disk are unavailable while UnClassic is enabled (shut down and turn UnClassic off in
  **Mac Settings → UnClassic** first), host HFS volumes are not shared into Linux, and Linux apps
  that draw their own titlebars (such as Firefox) retain inner minimize/maximize/close controls
  inside the Platinum frame.

### Guest Tools

In **Finish Installation**, select **Start Guest Tools setup when Finder opens** to have
SheepStation insert the disc and ask Mac OS 9 to open the wizard.
Choose **Start without extras** to skip setup. Once you finish installation, SheepStation will skip the
separate Guest Tools prompt for this Mac for the rest of the session. You can still choose
**Insert Guest Tools** manually.

If Mac OS is still reading the system disk, automatic setup can repeat its check twice
before inserting the disc. If the drive stays empty, wait for disk activity to stop,
then choose **Insert Guest Tools** in the optical drive menu. Manual insertion requires
another click after a busy warning. To change discs, select the current disc in Finder
and press **Command-Y** before inserting the next one.

If **Insert Guest Tools** is unavailable because the UnClassic volume is mounted, shut down
the Mac and turn off **Mac Settings → UnClassic**. Start the Mac and insert Guest Tools.
To bring the UnClassic volume back, eject Guest Tools, shut down, turn UnClassic back on
and start the Mac with the second disk slot free. Your Linux files and app choices are preserved.

If CD AutoPlay is off, open **SheepStation Guest Tools** in Finder and double-click
**Setup Guest Tools**. If the icon is out of view, click inside the disc window, type
**setup** to select it and press **Command-O**. SheepStation leaves the AutoPlay preference alone.

When opened automatically on first start (`Start Setup`), the wizard leaves **Network Check**,
**Shared Folder Helper**, and optional extras unchecked by default; opening **Setup Guest Tools**
manually checks its full default set. In **Guest Tools 20**, click a tool name or use Up and Down
to read its description beneath the list without changing checkboxes. Press Space or click a
checkbox to toggle a tool. **Clear All** lets you start with one tool. **Defaults** restores the
choices for the way you opened the wizard.

Choose **Review** to see the tools in launch order. **Back** preserves your choices.
Only **Run Tools** opens the selected tools. Escape cancels before launch.
Older discs may have a single **Continue** button.
The completion summary reports **Installed**, **Removed**, **Canceled**, or **Failed**
for tools that return a status (**Unconfirmed** means setup received no result; on older discs,
**Ran** means only that the tool opened). Unchecked tools stay out of the summary.
**Direct Pointer** (`SheepStation Pointer`), **Finder Hibernate Menu**, and
**QuickTime Webcam** install system extensions. If tools report changes that need a restart,
the summary offers **Restart** and **Later**. One restart applies those changes together.
Save open work first. Pressing Return chooses **Later**. On a restart, SheepStation attempts to
eject the first-start disc so the wizard stays closed. If it opens again, choose **Cancel**.

The choice applies only to that startup. SheepStation waits briefly for Finder, then
allows up to 30 seconds from desktop confirmation for a busy host dialog or storage action
to clear. If that times out, choose **Insert Guest Tools** manually.
If you cancel startup, the drive is in use, or the
option is unavailable (for example, on an imported Mac), use the drive menu when ready.

**Insert Guest Tools** (**Devices → Optical Drive → Insert Guest Tools** in the running Mac window,
or **Mac Settings → CD/DVD**) puts the *SheepStation Guest Tools* disc in a running Mac. It is
enabled only while the Mac is running, its drive is empty, and the **UnClassic** volume does not
occupy the second disk slot. Otherwise the menu explains why the option is disabled. (When **Finish
Installation** queues Guest Tools setup with an UnClassic Mac, SheepStation automatically defers the
UnClassic volume for that startup.)
SheepStation removes Guest Tools from the boot configuration before the next start so the ROM boots
from the hard disk. The disc carries a generated top-level `Read Me`, `Setup Guest Tools` (the
guided wizard app), `Guest Tools Index`, and one folder for each of its **17 components** (16 wizard entries):
**Direct Pointer**, **Secure Web Certificate**, **Classic Web Starter**, **Set Time Zone**,
**SheepStation Printer**, **Finder Hibernate Menu**, **QuickTime Webcam**, **Network Check**,
**Shared Folder Helper**, **Desktop Setup**, **Guest System Report**, **System Preset**,
**Get Classic Software**, **SheepStation Settings**, **SheepStation Dock**, **SheepStation Agent**, and **Hosted OpenGL**.

- **Direct Pointer** installs the `SheepStation Pointer` extension into `System Folder:Extensions`
  so your host macOS cursor tracks 1-to-1 inside Mac OS 9 without relative-mouse capture (requires
  a restart).
- **SheepStation Printer** installs the `SheepStation PDF` PPD into
  `System Folder:Extensions:Printer Descriptions:`, creates the `SheepStation PDF` LPR desktop
  printer pointing at `10.0.2.2` (in-process route on port 515, no host port bound), sets it
  as the default printer, and offers **Print Test Page**. Press Return for **Done**. Jobs are converted with Ghostscript
  (`gs -dSAFER`, using system `gs` or SheepStation's optional one-click PDF converter installed into
  `~/Library/Application Support/SheepStation/tools/ghostscript/`, and falling back to `.ps` if
  neither is installed) and saved into your chosen prints folder (default
  `~/Documents/SheepStation Prints/`). Click **Print…** on the finished print notification to open
  **Print to macOS Printer** and forward the job straight to your **System Default Printer** or any
  macOS CUPS printer.
- **Desktop Setup** optionally adds a `Classic Mac Links` folder on the Desktop (Macintosh Garden,
  Mac OS 9 Lives, FrogFind, 68k.news, and SheepStation), reversibly moves stock Mac OS 9 Desktop
  aliases into `Unused Desktop Items`, and installs four SheepStation wallpapers into
  `System Folder:Appearance:Desktop Pictures:` while setting your chosen Desktop picture.
- **System Preset** (credited to Mac OS 9 Lives contributors DieHard and macTron) previews and
  reversibly disables unused Mac OS 9 services (Multiple Users, USB Printer Sharing, and unused
  iTunes portable device drivers); undo any change with **System Preset → Restore Snapshot** or
  Mac OS 9's **Extensions Manager**.
- **Get Classic Software:** **Devices → Optical Drive → Software Library…** provides a 1-click
  workflow that downloads and prepares your selected classic apps, add-ons, and native Mac OS 9
  Appearance Manager themes on the host and inserts a single self-contained Classic Software disc
  holding both the installer app and the software payload (works with SheepSSL off, with no disc
  swap).
- **SheepStation Settings:** period-authentic 3-tab Mac OS 9 control panel (**General**,
  **Hardware**, and **Sharing & Network**) that lets you rename your Mac live, toggle host-parity
  settings on the fly (host audio mute, display resolution lock, PDF Printer **Open in Preview**),
  stage next-restart RAM (`64 / 128 / 256 / 512 MB` — choose `768` or `1024 MB` in host **Mac
  Settings → Mac Memory**), inspect live host integration status (works with Networking Off, VDE
  Bridge, or Internet NAT), and jump straight to the matching section of **Mac Settings** with clean
  pointer release and macOS focus handoff. Optionally copies a self-contained application into
  `Control Panels` (also reachable via **Apple menu → Control Panels**) or `Apple Menu Items` with
  zero extensions or INITs.
- **SheepStation Dock:** optional floating classic dock for Mac OS 9 giving quick access to
  Control Panels, Apple Menu items and Desktop apps. It changes the System Folder only if you
  choose **Install...** in it.
- **SheepStation Agent:** optional background-only login helper for cooperative host-driven
  automation (`open`, `activate`, `quit`, and listing Finder windows). Opt-in only (unchecked by
  default in Setup Guest Tools); only responds when the host explicitly arms the session
  (`NS_GUEST_AGENT_ARM=1` and a per-session nonce). To reverse, delete **SheepStation Agent** from
  `System Folder:Startup Items` or re-run **Setup Agent** and choose **Remove**.

When a newer app ships an updated Guest Tools disc or component, the Optical Drive menu shows
**Insert Guest Tools (Update Available)** and **Mac Settings → CD/DVD** shows an **Update
available:** cue (a Mac that has never had Guest Tools inserted shows no update banner). See
[Guest Tools & Setup Wizard](../SheepShaver/docs/USER-HANDBOOK.md#guest-tools--setup-wizard) for
user steps and reversal paths; how the disc is built and how to add a component are in
[Guest Tools disc internals](DEVELOPMENT.md#guest-tools-disc-internals).

## Supported media

The fresh-install NewWorld picker accepts `.dmg`, `.iso`, `.toast`, and `.cdr` with valid CD/APM
content and non-empty 2,048-byte sectors; the import picker accepts only the writable ATA/APM
system-disk layout above; OldWorld accepts ordinary disk images. Guided 9.2.2 installs use native
read-only ATAPI plus a separate system disk (4 GiB default, 2–32 GiB), while legacy media-only and
combined-disk VMs keep their existing compatibility behavior. See
[`BOOT-MEDIA-FORMATS.md`](../docs/newworld-boot/BOOT-MEDIA-FORMATS.md) for the exact format model
and `sheep media inspect`, `wrap`, and `create` CLI equivalents.

| Action | What it accepts | Where writes go |
|---|---|---|
| **Import** in the Library (**File → Import SheepShaver Settings…** / **Import Mac…**) | A SheepShaver preferences file | Imports configuration; it is not a disk-image importer |
| **Finder double-click** or drop onto SheepStation | A `.sheepvm` Mac bundle or `.sheepstation` file | Opens or imports the Mac bundle directly |
| NewWorld guided **Mac OS 9.2.2 installer** | A compatible CD/APM ISO | ISO stays read-only; guest writes go to the Mac's own system disk (2–32 GiB, default 4 GiB, named after the Mac) |
| NewWorld guided **Import Existing System Disk** | A writable bootable ATA/APM disk | A verified clone/copy becomes the Mac's own system disk; the selected source is never attached or changed |
| **Mac Settings → Shared Folders** | Main shared folder (`Choose Shared Folder…`, while shut down) plus **More Shared Folders** (`Add Shared Folder…` / `Add Read-Only Folder…`, live while running) | Appears in the guest under `Unix`; guest writes and deletes immediately affect read/write folders (including symlink targets) |
| Existing legacy NewWorld media VM | Its previously recorded HFS/APM/ISO source | Compatibility wrapper/copy behavior is preserved |
| OldWorld **Use Existing** / Add Disk | A directly attached disk image | The selected file itself is writable and must not be shared by running VMs |

## ROM selection

### Automatic NewWorld ROM selection

Without an explicit override, ordinary NewWorld launches read the `tbxi`/`chrp` ROM from the
selected boot volume's blessed System Folder (re-discovered on Restart, restore, or source change;
caches/global assets never substitute for missing media):

| Startup role | Automatic ROM source |
|---|---|
| Native installer or recovery | Installer ISO |
| Native installed system | System disk, even with a data CD inserted |
| Legacy media or combined disk | First disk source, using its recorded boot partition when present |

The supported path is **Mac OS 9.2.2** with the exact `v02.28` ROM from its boot media. Exact
`v02.24`/`v02.27` selection is less tested with incomplete install/graphics/restore/lifecycle
acceptance, and a natural matched-media `v02.27` pairing remains unestablished. For 9.2.1 media,
expand **Advanced: using Mac OS 9.2.1 media? (less tested)** on **Select a Mac Name** and pick
9.2.1 (the guest must report that version and reach Finder before the disk is accepted). Validated
manual overrides remain available; the runtime verifies the decoded ROM and complete patch plan
before launch and refuses unsupported, missing, or ambiguous ROMs. See the
[supported NewWorld ROM table](../docs/newworld-boot/SUPPORTED-ROMS.md) for exact identities and
OS/guest-VM pairing limits.

**Discovery rules and limits:** reads System Folder blessing/Finder metadata (not English filenames),
caches extracted/selected ROMs in an atomic content-addressed cache, and records provenance in the
manifest and per-launch `rom-source.json` (describing the read snapshot, not a full-disk digest).
Classic HFS supports fragmented forks and overflow extents; HFS+ supports bare/wrapped volumes
within a 64 MiB catalog limit and 16 MiB extents-overflow tree limit (complete primary extents
required in the volume header). Malformed layouts or multiple `Apple_HFS` partitions without an
explicit boot-partition choice or manual override refuse before launch; read-only discovery does not
establish general filesystem consistency or qualify new ROM families.

Existing NewWorld manifests without a nonempty `rom_override` adopt automatic mode (historical
`rom_path` is generated metadata, not a manual override); explicit overrides stay intact. Imported
NewWorld prefs keep literal ROM paths as overrides and treat profile placeholders as automatic.
OldWorld keeps its supplied ROM and prefs.

### Choose a NewWorld ROM override

Expand **Advanced: use a different ROM (optional)** on **Choose Your Mac OS Installer** / **Choose
an Existing System Disk**, or for a stopped existing Mac use **Mac Settings → ROM & Compatibility
→ Choose ROM…** (**Use Boot Media ROM** restores automatic mode). Both validate before saving.

Standalone `sheep boot --profile …` and diagnostic profiles keep pinned ROMs configurable via
`~/.config/sheep/assets.toml` or `NS_SHEEP_ROM_*` (not implicit overrides for ordinary SheepStation
boots). Trampoline payloads come from the validated ROM container without a separate ELF dependency;
no Apple ROM bytes are included in the app or repository.

## Files, settings, and recovery

### Library and running Mac windows

- **Bundles and manifest (`vms.json`):** VM bundles live in
  `~/Library/Application Support/SheepStation/VMs/`. Use **Machine → Show Files in Finder** in
  SheepStation's Library menu bar (or **Actions → Show Files**) instead of editing `vms.json` by
  hand. You can also double-click `.sheepvm` bundles or `.sheepstation` files in Finder to open or
  import them. If `vms.json` is damaged, SheepStation refuses writes rather than showing an empty
  library, keeps your Macs on disk, and offers **Try Again** and **Show Library in Finder** until
  you repair or move it aside.
- **Library and running Mac lifecycle:** **Mac List** (inspired by Connectix Virtual PC 6; 1000 × 720
  pt on first open, min 520 × 320, reopening at 560 × 440 after closing) lists Macs on the left
  beside **New Mac**, **Mac Settings…**, and **Start Up** (while running, the detail header shows
  **Mac Settings…**, **Power…**, and **Bring Display to Front**; **Open Mac**, **Shut Down**,
  **Restart**, **Finish Installation…**, **Show Files**, **Create Bug Report…**, and **Force
  Stop…** live in **Actions** and SheepStation's **Machine** menu; install guidance shows here only
  while unfinished or needing recovery). Closing the Library window keeps SheepStation and any
  running Macs alive in the Dock (reopen via Dock click, **Window → Mac List** in SheepStation, or
  **Window → Show Library** in `SheepStation Machine.app`). Quitting SheepStation (`Cmd+Q` or
  **SheepStation → Quit SheepStation**) while Macs are running prompts with **Force Them to Stop
  and Quit** or **Go Back** so active sessions are not lost by accident. Starting a Mac opens its
  display in `SheepStation Machine.app` (showing a booted-OS Dock badge); **Bring Display to
  Front** in the Library or **View → Show Emulator Window** / **Hide Emulator Window** in
  SheepStation's menu bar raises or hides the guest display without stopping Mac OS. If a confirmed
  shutdown lingers and SheepStation sees Time Synchronizer running repeatedly, it may suggest
  checking for a yellow **Network Time Error**. Choose **Open Mac** (in **Actions**) and close
  the warning if present, then let shutdown finish. If the warning mentioned an invalid time zone,
  select your city in **Control Panels → Date & Time** on the next boot; SheepStation leaves
  guest dialogs and time settings under your control.
- **Snapshots, Suspend & Close, and Finder Hibernate:** On supported Mac OS 9.2.2 Macs (**Coherent
  Memory**, UnClassic off), choose **Machine → Save Snapshot** (or use the **Snapshots** card in
  the Library detail pane) to save immutable whole-machine snapshots, **Machine → Suspend & Close**
  to hibernate the Mac and close its window (**Resume** restores where you left off), or **Special
  → Hibernate** inside the Mac OS 9 Finder after installing **Finder Hibernate Menu** from Guest
  Tools. Otherwise use **Special → Shut Down** inside Mac OS (or **Machine → Shut Down…**) for a
  clean shutdown.
- **Running Mac window, toolbar, and Seamless Mode:** Each running Mac window (`SheepStation
  Machine.app`) saves its normal frame and fullscreen choice by VM ID. If its display vanishes, the
  normal frame centers/fits on the primary display; if only the work area shrinks, it clamps on its
  original display. Its **View** menu provides **Lock Resolution**, **Display & Resolution…**,
  **Seamless Mode** / **Exit Seamless Mode** (floating Mac OS 9 windows directly over your macOS
  desktop, with a macOS menu-bar item and **Exit Seamless** Library button to switch back), and
  **Enter Full Screen**; its toolbar mirrors **Power**, **Devices**, **Lock** (Lock Resolution),
  **Display**, **Seamless**, **Mute**, **Pointer**, **CPU**, and **Library**.
- **New Mac** opens the Setup Assistant. In Beta 2 you choose a disk type, an OS and your
  media, then name and review your Mac. Old World adds a ROM page. UnClassic appears on
  eligible 9.2.2 installs when the runtime is present. After the first page, cancelling asks
  before discarding your choices. You cannot interrupt creation. **Mac Settings…** opens a
  separate window for that Mac without moving or covering its display. Left-hand
  Setting/Value rows mirror device menus and keep a stable inventory while running (locked controls
  explain why shutdown is required; **?** buttons open contextual help; Display and Advanced use
  flat aligned groups, with disclosures only for actual optional controls): **Mac Name**, **Mac
  Memory**, **Drive 1 · System Disk** (startup image + disk details), **Drive 2 · Work Disk** (work
  and removable disks), **CD/DVD** (inserted discs), **Guest Services** (SheepDisk / local software
  discs), **Shared Folders**, **Mouse & Keyboard**, **Networking**, **Sound**, **Display**,
  **PRAM**, **UnClassic** (per-Mac Linux toggle and runtime installer), **Storage & Recovery**
  (backup/restore/repair; Old World combined disk controls), **ROM & Compatibility**, **Advanced**,
  and expert-only **Diagnostics**. Closing waits for in-flight saves without stopping the guest.
- **Auto-save & media topology:** Settings save automatically (no Save button; the supported
  refresh-rate control applies live). Each VM keeps prefs, logs, screenshots, and bug-report bundles
  together. NewWorld boot sources stay outside the bundle as immutable input; current NewWorld
  installer VMs own a writable `system.dsk` separate from the read-only optical ISO, legacy
  combined-disk VMs keep `combined.dsk` as ATA device 0 (plus runtime optical device 1), and
  OldWorld CD-ROM selection stays stopped-only. **Import** in Library imports SheepShaver prefs
  (import system disks via **New Mac**). When a disk has a recognized older SheepStation
  driver and a supported partition map, SheepStation supplies the current driver in memory
  without replacing the file. Guest writes still go to the disk. For a permanent upgrade,
  [make and verify an updated copy](../SheepShaver/docs/DEV-ATA.md#upgrade-an-existing-image)
  while the Mac is shut down.
- **Disk management:** APFS `clonefile` backup, duplicate, resize, add, and remove.
- **Shared Folders and clipboard:** **Mac Settings → Shared Folders** exposes a main host folder
  (`Choose Shared Folder…`, changed while shut down) as `Unix` (off by default), plus **More
  Shared Folders** (`Add Shared Folder…`, `Add Read-Only Folder…`, `Remove`) that
  mount and unmount inside `Unix` immediately while Mac OS 9 is running. **Clipboard Sharing** in
  **Shared Folders** (`noclipboard`) is bidirectional and requires shutdown to change; Mac Roman
  text is verified, images and styled text are not.
- **Help, acknowledgements, and bug reports:** In SheepStation's Library menu bar, choose **Help →
  SheepStation Help** for the offline searchable FAQ, **Help → Third-Party Acknowledgements…** for
  offline bundled open-source notices, and **Help → Create Bug Report…** (or the Mac's **Actions**
  menu) to collect a redacted diagnostic ZIP (`graphics-route.txt`, logs, stats, prefs, and
  screenshots). **Actions → Copy Summary** copies only the short version for an issue: app and macOS
  versions, Mac OS target, graphics and memory, without file paths, logs or the Mac's name.
- **System architecture (`Mac Settings → Advanced`):** Choose **Coherent Memory** (default,
  recommended) or **New Classic** (experimental; offered only for installed 9.2.2 system disks
  with VM off; writes the real disk after taking an instant APFS snapshot that **Revert to before
  last New Classic session** restores). Takes effect next start; see
  [System architecture](../SheepShaver/docs/USER-HANDBOOK.md#system-architecture).
- **Hybrid Applications and Host Web Service (`SheepStation → Settings…`):** unfinished groundwork
  for future Mac OS 9 apps, off by default and not ready for general use. No bundled app uses them,
  so leave them off ([what they are](../docs/FAQ.md#what-are-hybrid-applications-and-host-web-service-in-settings)).
- **Hidden developer tools & naming:** **Expert mode** in App Settings (shared across VMs, stored
  beside the library so isolated acceptance libraries never touch the real one) reveals Diagnostics,
  JIT cache/expert settings, **Inspector** ([panels](DEVELOPMENT.md#feature-internals)), and **Host
  Runs…** (live emulators + recent slot runs with `DSErrCode [$AF0]`, matching `sheep runs --json`).
  These cannot fix an unbootable Mac.
  **Mac Settings → Mac Name** shows the Mac generation (Old World or New World).
  Macs that have reported an OS version show that instead. The host UI uses system
  typography, light/dark appearance, line icons, and native title bars.

### Back up and restore

For a stopped NewWorld Mac with a SheepStation-owned writable disk, **Mac Settings → Storage &
Recovery → Back Up Now…** reports logical size, filesystem allocation, host free space, worst-case
full-copy size, and the 256 MiB safety reserve before writing. It prefers copy-on-write clones (same
dialog authorizes full copies when unavailable; disks ≥20 GiB add a warning), atomically publishes a
verified disk + topology/startup-role descriptor in the bundle's `backups/` directory, and retains
the newest five (a restore also keeps the backup it restores, until the next backup). **Restore** saves a `pre-restore` rollback backup, verifies size, SHA-256,
identity, and (when installed) ATA/APM bootability, then atomically switches the manifest path and
startup role (leaving the current disk active on prior failure; the read-only installer ISO is never
modified).

### Work Disks and Software Library titles

- A **Work Disk** is a persistent user-sized second drive usable alongside a mounted disc (unlike
  the older Exchange Disk). Software Library titles copy out of the content-addressed download
  cache and mount **writable by default** so installers/saves persist. Fetch/preparation tracks
  producer-measured phases/bytes (indeterminate if total missing); **Cancel** reaps only that
  process group, cleans partials, preserves completed cache entries, and disappears once the
  non-cancellable copy/insert phase starts.
- **Two host transfer modes:** **drop files** onto a disk, or hand the whole disk to macOS
  (*Open on This Computer…* / *Put Back*, mutually exclusive like a USB stick — no background sync).
  Product disks are case-insensitive, non-journaled HFS+, mounted privately during handover;
  previews/Put Back ignore dotfiles (including nested `.DS_Store`; guest dotfiles stay untouched),
  refuse symlinks/special objects, preserve resource forks + type/creator, and refuse calmly if
  Mac OS holds an open file.
- **Dropping onto a running Mac's window:** readable disc images and Mac archives are inserted as
  discs (an unreadable image is refused with the reason); other host files and folders are copied
  onto the Work Disk (or another writable disk) when one is attached. Without one, the Mac takes
  one item per drop: the first file or folder arrives as a read-only disc holding it, with its
  resource fork and type/creator, and the rest are reported as not added. Drag it to your hard disk
  to keep it.
- **HFS+ naming & recovery:** Preserves host names through 63 chars (Mac OS 9 Finder may display
  ≤31 bytes, which does not shorten stored HFS+ names), checks MacRoman representability per path
  component (quoting unsupported characters; shortening cannot fix unrepresentable characters), and
  offers explicit conflict-free rename for colons (Cancel leaves host files unchanged). Late
  unsupported names return the unchanged disk and hold edits as **saved host changes** with
  **Retry Saved Changes** (verifies baseline match; requires fixing both reserved and unsupported
  names) or destructive **Discard Saved Changes**; Add Files, Remove, and VM deletion stay blocked
  during recovery or handover.
- **Detach & shape validation:** Unconfirmed native detach keeps the disk quarantined across
  restart (Quick Drop, Hand Over, Put Back prioritize cleanup safety over concurrent faults and
  never send guest window-close requests; launch requires explicit reconnect verification). Every
  materialized copy and launch/attach validates full HFS+ product shape (refusing malformed, HFS
  Standard, HFSX, journaled, locked, multi-partition, overlapping, or out-of-bounds images).

### Sound, Microphone, Camera, and Startup Chime

`Mac Settings → Sound` controls guest audio output, opt-in microphone and camera bridges, and the
per-Mac **Startup Chime**:

- **Audio output & quick mute:** New World Mac OS 9.2.2 Macs use KeyLargo Screamer audio. Use
  **Machine → Mute Audio** in the running Mac's menu bar (or **Mute Sound** in the Library panel)
  to silence host output temporarily without changing Mac OS 9's own Sound control panel.
- **Microphone Input (opt-in):** enable **Enabled (.AppleSoundInput)** and choose a **Microphone
  Device** (backed by standard macOS Microphone privacy permission) so classic Mac OS audio apps can
  record. Click **Disconnect Microphone** in the Library panel to cut access immediately while the
  Mac is running.
- **Camera Input (opt-in):** enable **Enabled (QuickTime Camera)**, choose a **Camera Device** (or
  **Test Pattern (Color Bars)**, backed by standard macOS Camera privacy permission), and run
  **QuickTime Webcam** (`Setup Webcam`) from **Guest Tools** so QuickTime apps can capture video.
  Click **Disconnect Camera** in the Library panel to cut access live.
- **Startup Chime:** new Macs get SheepStation's 3-second chime from
  `tools/generate_default_startup_chime.py`; existing manifests keep their prior choice. Reversible
  choices: restore SheepStation chime, no chime, or copy a WAV/AIFF/AIFC file (verified by file
  signature and macOS decoder, up to 32 MiB, copied into the bundle so Duplicate/Delete match).
  Plays once per supervised boot generation and stops on shutdown, Force Stop, Restart, or process
  exit.

Labelled **host-timed** because SheepStation direct-boots the Mac OS ROM without running the hardware
BootROM. No Apple chime is bundled, working-directory `startup.wav` is unused, and disabling guest
Sound disables the chime. The pane links to an
[independent historical sound archive](https://galaxy4productions.com/resources/?dir=audio/The%20Ultimate%20OS%20Sound%20Collection/Mac%20OS)
(users must hold rights to selected files; SheepStation neither supplies nor licenses them) plus
historical context ([startup-chime history video](https://www.youtube.com/watch?v=eMe9C4W8fVM) and
[Jim Reekes's account](https://reekes.net/sosumi-story-mac-startup-sound/), neither a download or
licensing source). There is no shutdown sound: SheepShaver mutes host audio while dismissing Mac OS
9's Power confirmation beep, without changing the Mac's own sound settings.

### Networking and AppleTalk

New Coherent Mac OS 9.2.2 Macs default to **Apple GMAC** and **Internet (NAT)**. Start the Mac
with its guest TCP/IP set to DHCP and it gets its IP address, router, and DNS server automatically.
If you're using an imported disk, check **Apple menu → Control Panels → TCP/IP** in Mac OS 9.
Choose **Ethernet** under **Connect via** and **Using DHCP Server** under **Configure**.

To change adapters, shut down the guest and open **Mac Settings → Networking → Ethernet adapter**.
**SheepStation host-call Ethernet (experimental)** is available on Coherent 9.2.2 Macs with
separate storage and automatic ROM v02.28. Switching adapters preserves the connection choice,
including **None** or **VDE Bridge**. Existing Macs without a saved connection receive NAT on launch.
See the [Ethernet setup and troubleshooting steps](../SheepShaver/docs/USER-HANDBOOK.md#connect-mac-os-922-to-the-internet).

**VDE Bridge** needs a running VDE switch at the configured endpoint; the app ships only the VDE
client library. Homebrew's `vde` package provides `vde_switch` if you want to run your own
([VDE setup](../docs/FAQ.md#does-networking-work)).

In `Mac Settings → Networking`, new NewWorld VMs default **AppleTalk startup** to **Fast
(Internet/NAT)** (shortening each of the 5 router-discovery waits from 500 ms to 50 ms, saving ~2.7 s
while keeping Open Transport and TCP/IP active). Choose **Compatible (AppleTalk/VDE)** for VDE or
physical networks needing router discovery; older/imported VMs keep compatible when unset, and
explicit choices persist across migration.

**SheepSSL secure web (experimental)** in `Mac Settings → Networking` lets Netscape and IE5 open
`https://` pages through Internet (NAT). It is per Mac: **Automatic** (on, the default), **On** or
**Off** (the text under the setting shows what Automatic currently means), and a change takes
effect at the next start; with **None** or **VDE Bridge** it is
unavailable. Each browser needs the SheepStation certificate installed once, from **Insert Guest
Tools** (see [Guest Tools](#guest-tools)). Setup, limits and troubleshooting are in the handbook's
[Secure websites (SheepSSL)](../SheepShaver/docs/USER-HANDBOOK.md#secure-websites-sheepssl).

**Simplify modern web pages**, just under it ([#47](https://github.com/khawkins98/SheepStation/issues/47)),
rewrites secure pages into plain HTML those browsers can show, with a "Simplified by SheepStation ·
View original" line at the top of each. It is per Mac: **Automatic** (on, the default), **On** or
**Off**, takes effect at the next start, and is greyed out while SheepSSL is off for that Mac. It is
best effort and not a safety filter; see
[Simplified pages](../SheepShaver/docs/USER-HANDBOOK.md#simplified-pages).

### Graphics adapters and input

- **NewWorld Display adapters (`Mac Settings → Display`):** New 9.2.2 Macs default to
  **SheepStation Display**; the pre-start graphics chooser modal is retired, and raw `sheep boot`
  CLI `newworld-native-product-v0228` defaults are unchanged. Deprecated manual options live under
  **Deprecated** in Display settings:
  - **SheepStation Display (default):** native framebuffer with accelerated 2D QuickDraw enabled by
    default (stock NDRV accelerates 16-bit and 32-bit opaque rectangle fills and `srcCopy` blits `>= 64 px`
    with zero Guest Tools installed; 8-bit depths, masked or blended transfer modes, and complex
    non-rectangular clips fall back transparently to stock Color QuickDraw), desktop and widescreen
    resolutions (filtered for BAR0 and classic 14-bit PixMap pitch), custom startup sizes,
    **Available Resolutions**, **Follow Window Size** on by default, and optional **Hosted OpenGL
    Preview** (default Off, via Guest Tools 17 or later or the standalone `Hosted OpenGL Setup.iso` recovery
    disc; SheepRazor v0.2.2 by Isaac Braud, GPL-2.0-or-later, with reversible backup/restore of
    Apple's `OpenGLLibrary`). **Hosted OpenGL Preview** accelerates OpenGL 1.1 / AGL titles (such as
    Quake III Arena, GLTron, and CINEBENCH) on SDL3 GPU/Metal and pauses saved-session snapshots
    while enabled (because host GPU contexts are process-local). Before running Install Hosted
    OpenGL in the guest, check **Mac Settings → Display**. Hosted OpenGL needs the ROM discovered
    on the startup partition. If this Mac uses a custom ROM, choose **Use Boot Media ROM** under
    **ROM & Compatibility**. If discovery cannot identify the partition, use a disk image with
    one bootable Mac OS 9.2.2 partition. If you already ran the guest installer, **Restore Apple
    OpenGL** on either setup disc restores the backed-up library.
  - **Standard Display (deprecated):** unaccelerated 2D compatibility option with desktop and
    widescreen modes, custom startup sizes, **Available Resolutions**, and optional **Hosted OpenGL
    Preview**.
  - **ATI Rage 128 Pro (deprecated):** manual compatibility option (`ati_graphics`; sole ATI 3D
    option) under `Deprecated` in `Mac Settings -> Display` for direct **RAVE**-only titles (such as
    RAVE-renderer Deus Ex) and software requiring Mac OS 9.2.2's own emulated ATI hardware drivers
    (nothing extra to install).
    Exposes persisted **Host 3D Renderer**: **Automatic** (uses Metal when available, combining
    compatible draws with per-draw CPU fallback) or **CPU only** (Linux and non-Metal hosts stay on
    CPU). Experimental Metal handles a bounded nearest-texture/depth/blend/perspective subset seen
    in Deus Ex, measuring 37.5% higher authenticated viewport presentation cadence under comparable
    host contention (not engine FPS, quiet-host benefit, or general acceleration).
  - **ATI Radeon R100 / Radeon 7200 (experimental, deprecated):** manual 2D-only option
    (`r100_graphics`) modeling Apple's OEM Radeon 7200; requires a user-supplied extracted
    `ATY,Rage6ag` driver, stays fixed at `640x480`, and can still leave incomplete repaints or enter
    a driver wait after unsupported work.
- **Follow Window Size & SDL3 sizing:** With **Follow Window Size** enabled (default on new managed
  9.2.2 SheepStation Display Macs; existing stored choices survive migration, absent pref remains
  Off; supported by SheepStation Display, Standard Display, and ATI Rage 128 Pro, disabled/fixed
  `640x480` on R100), a settled SDL3 window resize asks Classic Mac OS for the nearest mode (ATI
  Rage 128 Pro selects the largest valid mode from its live catalogue, lowering colour depth if
  required). Turning Follow off keeps the guest mode fixed and preserves aspect-ratio scaling inside
  the resizable native SDL3 guest window.
- **Mouse connection:** In **Mac Settings → Mouse & Keyboard**, **Standard** uses ADB on
  older Macs and USB when available on New World Macs. To keep automatic fallback but
  disable 16-bit movement, shut down the Mac and select **USB Mouse Movement → 8-bit
  (compatibility)**. Restore the original width before resuming a saved state. Legacy
  states use 8-bit. Each Mac remembers its own choice.
- **Input & Mouse speed:** **Mac Settings → Mouse & Keyboard** sets captured pointer speed
  (`mousegrabscale`, 25–400%, default 150%; applies only while captured, takes effect next start).
  With the software cursor, the first click inside a released guest window captures relative input
  without forwarding that click; losing focus or pressing `Ctrl+F5` (or configured hotkey) releases
  it, and hardware-cursor input remains absolute without auto-capture. Basic `a`/Shift ADB delivery,
  Finder `Command-A`, localized Select All, and blank-desktop click clearing without disk mutation are
  packaged-test verified (scope/limits in
  [`../SheepShaver/e2e/README.md`](../SheepShaver/e2e/README.md)).

### Accessibility (VoiceOver and outSPOKEN 9.0)

Host macOS VoiceOver navigates the `SheepStation` Library and Settings windows natively, while a
running Mac's framebuffer lives in `SheepStation Machine.app` (`Cmd+Tab` switches between them).
Choosing `Opt+Cmd` or `Cmd` as **Hotkey Modifier** (**Mac Settings → Mouse & Keyboard**, paired with
`F5` to release the mouse, `Return` for fullscreen, and `Esc` to exit fullscreen) avoids
collisions with VoiceOver's `Ctrl+Opt` chords. Inside Mac OS 9, `outSPOKEN 9.0` speaks Classic
controls directly: on MacBooks without a numeric keypad, use its keypad-free **Laptop** /
**PowerBook** layout, and use **Mute Sound** when needed so guest speech and VoiceOver do not talk
over each other (workflow notes from Edward Mendelson's `macos9osx.html`; full details in
[VoiceOver and outSPOKEN 9.0 in the FAQ](../docs/FAQ.md#how-do-voiceover-and-outspoken-90-work-with-sheepstation)).

## Automation (MCP)

SheepStation provides an opt-in local **Automation (MCP)** server so paired desktop MCP clients
(such as Claude Desktop, Cursor, or Codex) can observe or drive a running Mac only with your
explicit consent.

- **Off by default:** Fresh installs and upgraded libraries start with **Allow automation (MCP)**
  turned off for every Mac. No listener or socket exists while it is off.
- **Local-only pairing:** Open **SheepStation → Settings… → Automation (MCP)** and click **Pair
  New Client…** to issue a one-time pairing token (`ssmcp_v1_...`) for
  `SheepStation.app/Contents/MacOS/mcp-stdio-bridge`. Connections stay strictly on a private
  user-only (`0600`) Unix domain socket (never a TCP or network port).
- **Per-capability consent and data risks:** Enabling **Allow automation (MCP)** in **Mac Settings
  → Automation (MCP)** lets paired clients ask permission per capability: **Observe UI structure**
  (window titles, menus, controls, process list), **Share screen content** (kept separate because
  screen images can contain open documents or private text), **Control keyboard and mouse**, **Run
  Guest Agent actions** (`open`, `activate`, `quit`, and listing Finder windows), **Control Mac
  lifecycle** (pause, snapshot, restart, shut down), **Read files in Mac OS 9**, and **Run
  AppleScript in Mac OS 9**. Choose **Deny**, **Deny for This Session**,
  **Allow This Session**, or **Always Allow**. Reading files and running AppleScript have no **Always Allow**:
  files on disk can hold mail or saved passwords, and scripts can read or change files, run apps,
  reach the network, or leave items behind. Paths on your computer are redacted from replies, except
  inside read file contents and AppleScript outputs or error messages, and dev-only memory/register
  tools are compiled out of release builds.
- **Visible indicator and user priority:** When a client holds control or screen sharing, the Mac
  shows **Remote Control active** with a **Stop Control** button and a `[Remote Control: <Client>]`
  window-title indicator. Moving the mouse or pressing keys in the running Mac window immediately
  pauses client control. After **Pause** or **Stop Control**, clients cannot type, click, run Guest
  Agent actions, read files, run AppleScript, capture the screen or change the Mac's state (snapshot, restart, shut down) until
  you click **Resume**, even if they reconnect. They can still read window and menu structure if you
  allowed that, but not wait for changes to it. **Stop Control** also ends permission to read files and
  run AppleScript, so the client must ask again.
- **Audit log and revocation:** **SheepStation → Settings… → Automation (MCP)** logs every tool
  call and refusal across restarts (filter by client or Mac, **Export as Text…**, or **Clear
  Log…**). Revoking a client, clicking **Revoke All Clients…**, or switching **Allow automation
  (MCP)** off disconnects active sessions immediately. Permissions that
  last until the Mac stops are listed there too. Revoking one permission stops any work using it.
- **Turning automation on while a Mac is running:** Screenshots, input and most other host-side
  tools work immediately. **SheepStation Agent** actions, the process list (`process_list`) and
  foreground window details (`ui_snapshot`, foreground `wait_for` conditions, `verify`, and `then: "front_state"`) need settings that are applied when the Mac starts. Choose
  **Shut Down**, then **Start**. **Special → Restart** is not enough, because the same emulator
  process keeps running.
- **Checking a redraw** takes both **Observe UI structure** and **Share screen content**.
  A client can call `wait_for` with `condition: "frame_stable"` to compare three samples of the
  screen or a rectangle, then use `capture_frame` to check what appeared. If the client already
  saw a blank window, it can pass that capture's `signature` as `since` to require a change.
- **Reading files and script dictionaries:** `agent_read` lists folders and reads files on the Mac's own disks, with both forks,
  type and creator. `agent_get_script_dictionary` decodes an application's static AppleScript dictionary (`aete` and `scsz` resources) from its resource fork without launching the app, noting when dynamic terminology (`0x8000`) is declared. Both need **SheepStation Agent** from Guest Tools 17 or later and never change anything; they
  refuse the `Unix` disk, file servers and disks that are not HFS or HFS Plus.
- **Running AppleScript:** `agent_run_script` compiles and runs AppleScript inside **SheepStation
  Agent** from Guest Tools 18 or later (10 s default / 30 s max timeout, 16 KB source / 32 KB result limits). It is refused while a
  writable Shared Folder is mounted, pauses or stops cleanly on **Stop Control** or user input, and
  returns error `-619` cleanly if a script accesses `the clipboard` in the background agent.
- **Moving files:** MCP has no dedicated file-write tool (though AppleScript can write small files
  on Mac OS 9's own disks when no writable Shared Folder is mounted). For bulk transfers, use
  **Mac Settings → Shared Folders** and put files in the shared folder on your computer; they appear on the `Unix` volume in Mac OS 9. Changes and deletions
  made there affect the real files at once, and symlinks may lead outside the folder. Classic resource
  forks and Finder metadata may not survive, and only the first 2 GiB or so of a larger file can be
  read. See [Shared Folders in the FAQ](../docs/FAQ.md#does-the-unix-disk-expose-my-whole-mac).
- **Optional Guest Agent component:** **SheepStation Agent** is unchecked by default in Guest Tools.
  To remove the agent from Mac OS 9, delete
  `SheepStation Agent` from `System Folder:Startup Items` or run **Setup Agent** and choose **Remove**.

## Common remedies

| Message or symptom | What to do |
|---|---|
| **SheepShaver binary not found** | Run `cd SheepShaver && make build-ss`, or use **Choose SheepShaver…** to select an existing executable |
| **Not a recognisable SheepStation build** | The engine lacks the SheepStation engine marker. Rebuild it (`make build-ss`), choose a current build, or use **Use Built-in Engine** in a release app |
| **NewWorld setup is incomplete** | Check the emulator/launcher remedy. Check the selected boot media or explicit ROM override; see [ROM selection](#automatic-newworld-rom-selection). |
| Media is rejected | Choose bootable HFS/APM/ISO media, not an empty image; use `SheepShaver/tools/sheep media inspect IMAGE` for details |
| **…has an out-of-date built-in disk driver from an earlier SheepStation build** | A Removable Disk or system disk made by an older development build ([#58](https://github.com/khawkins98/SheepStation/issues/58)). SheepStation could not safely supply the current driver in memory and left the disk unchanged. Run the Terminal command shown to make a refreshed copy, then disconnect the old Removable Disk and reconnect the copy, or import the refreshed system disk as a new Mac |
| VM was created but did not start | Use **Retry Start**, or **Review Media** if preflight identifies the source image |
| Gatekeeper quarantine warning | Use SheepStation's **Clear Quarantine** button for the detected SheepShaver binary |
| A launch still fails | Open the VM's Inspector/Log or use **Machine → Show Files in Finder** (**Actions → Show Files**) and inspect `last_run.log`; create a bug-report bundle from **Help → Create Bug Report…** or the Mac's **Actions** menu |

## Developing SheepStation

Building the app and engine, release packaging, bundled licences, architecture, tests and the
feature plan are in [`DEVELOPMENT.md`](DEVELOPMENT.md). SheepStation is licensed under the GNU GPL,
version 2 or (at your option) any later version (`GPL-2.0-or-later`); see
[Licence](DEVELOPMENT.md#licence).
