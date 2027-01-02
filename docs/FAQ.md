# Frequently Asked Questions

User-facing questions about running SheepStation. This file is rendered into the app's Help
panel, which strips this heading and paragraph before displaying it (see
`stripDocumentPreamble` in `SheepStation/src/shared/escape.ts`) -- so anything written below
here is read by users, and anything written here is not. The panel renders only headings, `- `
lists, **bold**, `code` and links that are absolute `https://` URLs or `#anchors` in this file.

## Installing and setting up a Mac

### Which Mac OS version should I use?

Use **universal Mac OS 9.2.2**. SheepStation is built and tuned for it on Apple Silicon, reads
the ROM it needs from your installer (no separate ROM file), and picks the recommended settings
for you.

In the Beta 2 version of **New Mac…**, choose a new or existing disk, then click **Continue**.
The next page offers [SheepStation OS 9.3](#how-does-the-future-beta-2-os-93-setup-work)
by default. Choose **Classic Mac OS 9.2.2 (Faithful)** for a fresh Apple installation or
**Keep Mac OS 9.2.2 (Faithful)** to start from a copy of an existing disk without a CD.

For System 7.5 through Mac OS 9.0.4, choose **Older Mac OS versions (Legacy)** on the
second page. These systems are less tested and need a separate Power Macintosh ROM.
There is no scheduled removal. Back up an existing disk first. Legacy uses the disk in
place. In downloadable **v1.0.0-rc.5**, look for **Older Classic Mac OS 8.6 / 9.0
(Legacy / Advanced)** on **Select a Setup Method**.

If broad compatibility through a conventional full-machine emulator matters most to you, consider
[QEMU](https://www.qemu.org/docs/master/system/ppc/powermac.html). That is a different approach,
not a measured speed comparison.

### Where do I get the Mac OS 9.2.2 installer?

You need a disc image of the **universal Mac OS 9.2.2 install CD** (`.iso`, `.toast`, `.cdr` or
`.dmg`). Apple no longer offers it and SheepStation cannot include it. You do not need a separate
ROM file: SheepStation reads the ROM from the installer and checks it before creating anything.

- **If you own the CD**, image it with Disk Utility (File → New Image → Image from the CD, Format
  "DVD/CD master") and choose the resulting `.cdr` file.
- **If you download a copy**, software-preservation archives often list it as "Mac OS 9.2.2
  Universal" (extract `.zip`/`.7z` archives first). The universal 9.2.2 image is the gold standard
  and our automated test target; localized Mac OS 9.2.2 discs (including Japanese Shift-JIS and
  Traditional Chinese Big5 volumes) and other admitted Mac OS 9.2 ROM variants (such as the
  MacOS9Lives "Unsupported G4s" `10.2.1` disc, which installs via Drive Setup + Apple Software
  Restore, and `v02.27` 9.2.2 discs via CLI or manual ROM selection) also work well, while
  unrecognized or corrupted builds are refused.

You are responsible for having the right to use the software you supply. The
[installer guide](https://github.com/khawkins98/SheepStation/blob/main/docs/INSTALLER-MEDIA.md)
names the exact accepted image and how to check one.

### macOS says SheepStation can't be opened on first launch — what do I do?

Pre-release builds are ad-hoc signed and not yet notarized by Apple, so macOS Gatekeeper may block
the first launch.

- Click **Done** (or **Cancel**) on the macOS warning dialog.
- Open **System Settings → Privacy & Security**, scroll to **Security**, and click **Open Anyway**
  next to SheepStation.
- Confirm when prompted. You only need to do this once per downloaded release. After an update,
  macOS asks again.

When upgrading from an earlier release, keep your existing Macs in place: replace `SheepStation.app`
in Applications, launch it, and if a Mac shows a **Guest Tools** update notice in **Mac Settings**,
re-run **Setup Guest Tools** to pick up the newest utilities.

### macOS asks about devices on local networks. What should I choose?

The first time a Mac starts from its own disk, macOS asks **Allow "SheepStation Machine" to find
devices on local networks?** SheepStation Machine is the part of SheepStation that runs your Mac.
Mac OS 9 pauses until you answer, so if startup seems stuck, look for this question.

- **Allow** lets SheepStation Machine reach other devices on your own network. We have not tested
  which Mac OS 9 features need it.
- With **Don't Allow**, Mac OS 9 still starts, and a secure website still loaded in our test.

You can change the answer later in macOS **System Settings → Privacy & Security → Local Network**.

### How do I boot an installer ISO and install onto a new disk?

Open **New Mac…**. In downloadable **v1.0.0-rc.5**, choose **Install Mac OS onto a new Mac**.
In Beta 2, choose **Install Mac OS on a new Mac**, click **Continue**, then choose
**Classic Mac OS 9.2.2 (Faithful)** for Mac OS 9.2.2 alone. If you choose OS 9.3 in Beta 2,
follow the [two-disc instructions](#how-does-the-future-beta-2-os-93-setup-work) instead.

Select your installer on **Choose Your Mac OS Installer**. SheepStation creates a new disk
(4 GiB unless you pick another **Disk size**) and checks that you have room for it. Your
installer file is never changed or copied onto that disk.

- When Setup finishes, choose **Special → Shut Down** inside Mac OS.
- In SheepStation, choose **Eject Installer CD…** (or **Actions → Finish Installation…**), then
  **Eject CD & Start Mac**. The installed system starts automatically. SheepStation shows **Installation complete** once Mac OS 9.2.2 reaches
  the Finder from its own disk.
- In downloadable **v1.0.0-rc.5**, setting up OS 9.3 requires a successful Mac OS 9.2.2
  hard-disk boot, then a normal shutdown. Click **Install OS 9.3 Beta 1 Upgrade…** in the Library.
- If the installed system does not start, choose **Machine → Boot Installer Again** in
  SheepStation's menu bar, or open **Mac Settings → Storage & Recovery → Use Installer Next Time…**
  (and **Choose Another Installer…** or **Choose Installer for Next Start…** if you moved the
  installer file). Your system disk is kept.

The full walkthrough is in the
[app guide](https://github.com/khawkins98/SheepStation/blob/main/SheepStation/README.md#install-mac-os-922-on-a-new-disk).

### How does the future Beta 2 OS 9.3 setup work?

The new assistant is in development for Beta 2. The companion installs **OS 9.3 Beta 1**.
Downloadable **v1.0.0-rc.5** still uses the [Library upgrade](#how-do-i-boot-an-installer-iso-and-install-onto-a-new-disk).

Before changing an existing disk, back it up yourself if you want to return to 9.2.2.
The confirmation names the target Mac. Cancel leaves it unchanged. There is no uninstall
option or automatic restore point. Returning to 9.2.2 requires restoring your own backup.

Open **New Mac…**. On **How would you like to create your Mac?**, choose a disk type
and click **Continue**.

- For a new Mac, choose **Install Mac OS on a new Mac**. On **What would you like to install?**
  keep **SheepStation OS 9.3 (Recommended)** selected.
- For an existing 9.2.2 disk, choose **Use an existing Mac OS system disk**. On **How would you
  like to use your disk?** choose **Upgrade a copy to SheepStation OS 9.3**. Select the disk
  image and the CD image. SheepStation leaves the original disk untouched.

Both options need your universal Apple Mac OS 9.2.2 CD image. On **Review Your Mac**,
look for **SheepStation OS 9.3 (Enhanced)** and click **Create & Start**. To update a Mac
already in the Library, shut down an eligible Enhanced Mac and click **Choose CD & Set Up…**.
Select the same universal CD, check the target and click **Prepare & Start**. This updates
the Mac's own disk in place.

- Keep **256 MB**, the automatic **v02.28 ROM**, **Remember PRAM settings** on and **Apple OpenGL**.
- Start from the Apple CD. For a fresh disk, run **Mac OS Install** and choose **Quit** at the end.
  For an existing 9.2.2 disk, skip Apple's installer.
- Open **Install SheepStation OS 9.3** on the read-only **SheepStation 9.3** companion.
  Confirm the hard disk and options, then choose **Install** and **Restart**.
  Keep both discs through Restart.
- Once Finder starts from the hard disk, SheepStation ejects both discs automatically.
  If the Apple CD stays on the desktop, close any files on it and eject it in Finder.
  Setup Assistant may still appear on a new Mac.
- Shut down normally so the Library can verify the additions and show OS 9.3. Mac OS itself
  still reports 9.2.2. If setup is interrupted, shut down and choose **Continue Setup** or
  **Retry with CD…** with the same CD. Preserve your files and resolve any reported conflict
  before retrying. An incomplete install does not count as success.
- Guest Tools are separate and optional. Either **Faithful** option skips the OS 9.3
  prompts, companion media and upgrade writes.

### The installer says "This program cannot update the hard disk drivers... the disk has been formatted with a non-Apple disk utility." Is that a bug?

No. **Click Continue.** SheepStation uses its own disk driver, so the Installer rightly declines
to replace it with Apple's, and installation carries on.

### I attached a fresh/blank disk and got "This disk is unreadable by this Computer. Do you want to initialize the disk?" — is that right?

Yes. Click **Initialize**, choose a name and format (Mac OS Standard is fine for 9.x), then
install. A completely blank system disk gets no prompt at all; see
[Initializing a blank system disk](#initializing-a-blank-system-disk).

### Initializing a blank system disk

Usually you don't need to: SheepStation prepares the new disk from your 9.2.2 installer and
**Review Your Mac** says it is **ready to install**. If it could not (for example, with an
installer other than the universal 9.2.2 one), it creates a blank disk, marks it
**(unformatted)** on **Review Your Mac**, and shows this guidance in the running Mac window.

Mac OS does **not** offer to initialize a blank system disk; it starts the installer with only the
CD on the desktop. Initialize the disk yourself first:

- Open the Mac OS 9.2.2 CD → Utilities → Drive Setup, select the `<not initialized>` drive (the
  ATA drive on bus 0, ID 1; the CD is the ATAPI drive on bus 0, ID 0) and click **Initialize**.
- Accept the default format and name, and confirm.
- Quit Drive Setup, open the installer, and choose the newly initialized disk.

Only initialize the new, blank disk. The installer disc is read-only and is not changed.

### How big can the system disk be, and why is there a limit?

Fresh Install offers 2, 4, 8, 16 or 32 GiB (4 GiB by default). The disk file starts small and
grows only as Mac OS writes to it, but SheepStation checks that your Mac has room for the full
size so it cannot run out mid-install.

32 GiB is the largest size **tested**, not a Mac OS or emulator limit: each size was installed and
started up to the Finder in testing.
The emulated drive can address up to 128 GiB, and HFS+ goes far beyond that. The old rule that
Mac OS 9 must start from the first 8 GB of a disk came from the firmware of some early New World
Macs; SheepStation does not use that firmware, and 16 and 32 GiB disks started up normally.

An existing Mac's system disk cannot be resized. For more room, add a **Work Disk** (**Mac
Settings → Drive 2 · Work Disk**) of up to 8,000 MB. After an unclean shutdown, Mac OS checks its
disk at the next startup, which takes a little longer.

### What does “Import SheepShaver” import? How do I bring a disk image or Mac bundle?

**File → Import SheepShaver Settings…** (or **File → Import Mac…** in the running Mac window)
imports a SheepShaver preferences file. For a disk image or installer, open **New Mac…**.
To open or import a `.sheepvm` bundle or `.sheepstation` file, double-click it in Finder
or drop it onto SheepStation.

- **Install Mac OS on a new Mac** keeps the installer ISO read-only and creates a new system disk
  that belongs to the new Mac.
- **Use an existing Mac OS system disk** with Mac OS 9.2.2 copies a bootable ATA/APM disk with
  `Apple_Driver_ATA` into a managed `system.dsk`, showing the space it will need first. Your
  original is never attached or changed. Optical media, bare HFS volumes, locked masters and
  damaged partition maps are refused, and the copy is accepted only after it starts Mac OS 9.2.2
  up to the Finder
  ([details](https://github.com/khawkins98/SheepStation/blob/main/SheepStation/README.md#import-an-existing-mac-os-922-system-disk)).
- In Beta 2, choose **Keep Mac OS 9.2.2 (Faithful)** to start the copy directly, or **Upgrade a
  copy to SheepStation OS 9.3** and provide your universal 9.2.2 CD.
- With **Older Mac OS versions (Legacy)**, Mac OS writes directly to the disk image you
  choose. Keep a separate backup.

### Why is my Mac's disk called "My Mac.dsk" and its volume "My Mac"?

A **Fresh Install** names its system disk after the Mac: the file inside the `.sheepvm`
bundle (for example `My Mac.dsk`) and, when SheepStation pre-formats the disk, the volume on the
desktop.

- The volume name follows Mac OS rules: at most 27 characters and only characters Mac OS 9 can
  show. A `:` or `/` between words is dropped (`Ken's Test: Mac 9` becomes `Ken's Test Mac 9`),
  other unsupported characters such as emoji are left out, and a name with nothing usable left
  becomes `Macintosh HD`. A blank disk (the fallback) is named in Drive Setup.
- The file name keeps the Mac's name but replaces `/` and `:`, drops leading dots, and is cut at
  64 characters. If nothing usable is left, or the bundle already uses that name (such as
  `Exchange`), it is `system.dsk`.
- **Renaming a Mac later does not rename its disk file or volume.** Rename the volume in the
  Finder if you like; leave the file alone, because the Mac's settings record it.
- Macs created before this change, and imported system disks, keep `system.dsk`.

### Can I attach a floppy disk, Zip disk, or USB storage?

Not as floppy, Zip or USB hardware yet. You can import a writable ATA/APM HFS
image into an installed New World Mac: SheepStation verifies it and copies it into the Mac's
bundle, leaving your original untouched, and Mac OS sees the copy as a removable ATA disk. Shut
down before importing, reconnecting or disconnecting it. A removable disk and a CD cannot be
attached at the same time, because both use ATA device 1.

### What are "Old World" and "New World"?

Two generations of emulated PowerPC Mac. If you're unsure, pick New World for the recommended Mac
OS 9.2.2 setup.

- **Old World** runs System 7.5 through Mac OS 9.0.4, using a classic Power Macintosh ROM you
  supply and a disk you create or bring. Less tested.
- **New World** is a Power Mac G4 (AGP Graphics, "Sawtooth", `PowerMac3,1`) running universal Mac
  OS 9.2.2. SheepStation reads the ROM from your boot CD or system disk, so no separate ROM file
  is needed (an explicit supported ROM override is optional). Apple ROMs and Mac OS media are not
  bundled.

New World is not the earlier Blue & White G3 (`PowerMac1,1`, "Yosemite"), which used an older I/O
controller.

## Running and managing Macs

### A Mac says it's running, but I can't find or bring back its window.

Click **Bring Display to Front** in the Library (or **Open Mac** in the Mac's **Actions** menu /
**File → Open Mac**). If the window still doesn't appear, it may be on another macOS Space: check
Mission Control, or Cmd-Tab to `SheepStation Machine.app`.

### How do I stop a Mac that's stuck, frozen or not responding?

Choose **Force Stop** in the Mac's **Actions** menu (or **Machine → Force Stop…**). SheepStation asks
first, then ends the Mac within about 15 seconds, like pulling the plug. Anything not saved
in Mac OS is lost.

### How do I take a screenshot (a picture of the old Mac's screen)?

Click **Screenshot** in the Library while the Mac runs, or choose **Machine → Take Screenshot** in the
Mac's own window. The picture is saved on this computer in **Pictures → SheepStation Screenshots**,
named after the Mac with the date and time. The message that says so appears in the Library.

### What happens when I close the Library window or press Cmd+Q?

- **Closing the Library window** keeps SheepStation and any running Macs alive in the Dock. Click
  the Dock icon or choose **Window → Mac List** to reopen the Library.
- **Quitting SheepStation (`Cmd+Q` or SheepStation → Quit SheepStation)** checks whether any Macs
  are still running. If one or more Macs are active, SheepStation asks whether to go back or force
  them to stop and quit so you do not lose unsaved work by accident.

### How do I make a copy of a Mac, or change its screen size?

- **Copy:** shut the Mac down and choose **Duplicate** in its **Actions** menu. The copy gets its
  own system disk, Work Disk and snapshots, so changing those on one Mac never changes the other. If
  a Work Disk is open on this computer, put it back first. A Work Disk or Library disk stored outside
  the Mac stays with the original. An Old World Mac's copy keeps using the same outside disks as the
  original: do not run both at once.
- **Screen size (resolution):** shut the Mac down and choose **Mac Settings → Display → Startup
  Resolution**. To change it while the Mac runs, use **Apple menu → Control Panels → Monitors**.

### What happens when I choose Restart?

On supported Mac OS 9.2.2 Macs (New World, Coherent Memory), **Special → Restart** (or **Power →
Restart** in the running Mac toolbar, or **Machine → Restart…**) restarts the Mac inside
the same running emulator process. The window stays open while memory, disks and hardware reset
and Mac OS starts again, keeping PRAM settings when **Remember PRAM settings** is on. **Old World** Macs and **New
Classic** shut down cleanly instead, so you can start them again.

After a fresh 9.2.2 install, finish or quit Setup Assistant first; otherwise it may block Restart.

### Why doesn't the Mac beep when I shut it down from SheepStation?

When you click **Shut Down** (or **Restart**) in SheepStation, it presses the emulated Power key.
Mac OS answers with its "Are you sure you want to shut down your computer now?" dialog and alert
sound, and SheepStation confirms the dialog for you. It mutes its own audio output meanwhile,
so the shutdown is quiet, like
**Special → Shut Down** on a real Mac. Your Mac OS sound settings, including your own mute, are
not changed. (Developers can keep the beep with `NS_QUIET_SHUTDOWN=0`; it is not an app option.)

### What is in Guest Tools 20, and how do I install or update it?

**Guest Tools 20** is a built-in Mac OS 9.2.2 CD carrying 17 small utilities for day-to-day Mac OS 9
use. During **Finish Installation**, SheepStation can insert and open it automatically, or you can
mount it any time from **Devices → Optical Drive → Insert Guest Tools**.

- Open **Setup Guest Tools** for a guided checklist and a single combined Restart. The 17
  components are **Direct Pointer** (smooth 1-to-1 mouse tracking via the `SheepStation Pointer`
  extension), **Secure Web Certificate** (for SheepSSL), **Classic Web Starter**, **Set Time
  Zone**, **SheepStation Printer** (one-click **SheepStation PDF** setup), **Finder Hibernate
  Menu**, **QuickTime Webcam** (`Setup Webcam`), **Network Check**, **Shared Folder Helper**,
  **Desktop Setup**, **Guest System Report**, **System Preset**, **Get Classic Software**,
  **SheepStation Settings** (in-guest display, 64-512 MB RAM, and network panel), the optional
  floating **SheepStation Dock**, **Hosted OpenGL Preview** (optional SheepRazor 0.2.2
  `OpenGLLibrary` exchange for 32-bit Standard/SheepStation Display), and **SheepStation Agent**
  (optional background helper for explicit host-armed automation, unchecked by default).
- When a newer SheepStation release ships an updated Guest Tools disc, **Mac Settings** shows an
  update notice so you can re-run **Setup Guest Tools** in one pass.

### How do Snapshots, Suspend & Close, and Finder Hibernate work?

On supported Mac OS 9.2.2 Macs (**Coherent Memory**, with UnClassic off), you can save and restore
the entire running machine state (memory, open apps, and disk):

- **Save Snapshot** (**Machine → Save Snapshot** or the **Snapshots** card in the Library detail
  pane): saves an immutable point-in-time snapshot you can restore later while shut down. Restoring
  one puts the Mac's disks back as they were too, so anything saved since then is lost.
- **Suspend & Close** (**Machine → Suspend & Close**): saves the running Mac and closes its window
  so **Resume** picks up right where you left off. Add files to its Work Disk before you suspend or
  after you resume: Resume puts the disks back as they were.
- **Finder Hibernate:** after installing **Finder Hibernate Menu** from Guest Tools, choose
  **Special → Hibernate** inside Mac OS 9 to suspend straight from the Finder.

Whole-machine snapshots and Hibernate are unavailable while **UnClassic** or **Hosted OpenGL
Preview** is enabled on a Mac.

### Does Seamless Mode let Mac OS 9 windows sit alongside macOS windows?

Yes. In the running Mac window (`SheepStation Machine.app`), choose **View → Seamless Mode** (or
click **Seamless** in the toolbar) to float classic Mac OS 9 windows directly over your macOS
desktop. To return to a normal framed window, choose **View → Exit Seamless Mode**, click **Exit
Seamless** in the Library controls, or use **Exit Seamless Mode** in the macOS menu bar item.

### Can Mac OS 9 use my Mac's microphone and camera?

Yes, both are opt-in per Mac in **Mac Settings → Sound** and use standard macOS privacy prompts:

- **Microphone Input:** enable **Enabled (.AppleSoundInput)** and choose a **Microphone Device** so
  classic Mac OS audio apps can record from your Mac's mic.
- **Camera Input:** enable **Enabled (QuickTime Camera)**, choose a **Camera Device** (or **Test
  Pattern (Color Bars)**), and run **QuickTime Webcam** (`Setup Webcam`) from **Guest Tools** so
  QuickTime apps see the camera.
- While a Mac is running, you can cut access immediately using **Disconnect Microphone** or
  **Disconnect Camera** in the Library controls.

### Do I need to set boot flags for a normal NewWorld Mac?

No. SheepStation picks the Mac OS 9.2.2 machine, storage and **SheepStation Display** (with
deprecated Standard Display and ATI Rage 128 Pro options available in Display settings), and a
normal start turns on no debugging. Everything is in two places:

- **Mac Settings…** (per Mac): Mac Name, Mac Memory (RAM and Virtual Memory), Drive 1 · System
  Disk, Drive 2 · Work Disk, CD/DVD, Guest Services, Shared Folders, Mouse & Keyboard, Networking,
  Sound, Display, PRAM, UnClassic, Automation (MCP), Storage & Recovery, ROM & Compatibility, and
  Advanced (plus Diagnostics in Expert mode).
- **SheepStation → Settings…** (app-wide): UnClassic Linux Runtime, Automation (MCP) paired clients
  and audit log, the Emulator engine (choosing or returning to the built-in SheepShaver build and
  clearing quarantine), Expert mode (which reveals Diagnostics, JIT Cache Size, expert emulator
  settings, the Inspector, and **Host Runs…** in the Mac List), where your Macs are kept, and
  Downloaded software (view or empty the cache).

Raw `NS_*` variables are developer diagnostics.

### What are Hybrid Applications and Host Web Service in Settings?

They are unfinished groundwork for future Mac OS 9 apps, and they are not ready for general use.
SheepStation includes no apps that use them yet. Both are off by default; leave them off. While
**Hybrid Applications** is on, SheepStation can refuse to save a snapshot or suspend a Mac. To undo
that, clear **Enable Hybrid Applications** in **SheepStation → Settings…**, shut down the Mac and
start it again.

### How do I add software to a Mac?

After installing Mac OS 9, choose **Devices → Optical Drive → Software Library…** in the Mac
window (or the toolbar's **Devices** menu). It prepares freeware and demo classics; for titles
available only from their source, the Library says so and opens that page. For CueSheet and
SheepDisk, see [Sheep Apps](#sheep-apps) in **Apps & Utilities**.

To add your own, choose **Insert Optical Disc…** (in the running Mac window's **Devices → Optical
Drive** menu) or **Insert Disc…** / **Insert Folder…** (in SheepStation's menu bar or **Mac
Settings → CD/DVD**) and pick a disc image, folder or archive, or drag one onto the running Mac
window. SheepStation unpacks it and mounts it as a disc on the Mac's desktop.

Library titles are writable copies by default; to run a title as published, untick **Keep what I
do with these titles** before fetching it. The original download is always kept.

### Sheep Apps

For CueSheet and SheepDisk, start your Mac OS 9.2.2 guest with Shared Folders disconnected and an
empty CD/DVD drive. Open **Software Library → Apps & Utilities → Sheep Apps** and choose
**Download and Insert Sheep Apps**. If your build has no download channel, open **Guest Services**
from the entry and choose **Insert Sheep Updates…** with your trusted local disc image.

In Finder, open the **Sheep Updates** disc and copy the entire **Sheep Updates** folder to the Mac
OS Desktop. Keep any existing copy. Open **Sheep Update** from the copy, choose **Update Now**, and
select the apps you want to install.

### What is a Work Disk?

A second hard disk that keeps its contents. Choose **Mac Settings → Drive 2 · Work Disk → Create
Work Disk…**, name and size it, and it appears on the desktop alongside any mounted disc.
SheepStation creates one only when you ask. If you create it the first time the Mac runs after
installing Mac OS, choose **Shut Down**, then **Start Up**, to use it; **Restart** is not enough.

### How do I move files between my computer and a Mac's Work Disk?

To copy a few files into Mac OS or save work back out, use the Work Disk. To read a folder of files
once, use **Insert Folder…**, which makes a read-only disc. To keep one folder visible on both sides
all the time, use [Shared Folders](#does-the-unix-disk-expose-my-whole-mac).

- **Drop files on it.** In **Mac Settings → Drive 2 · Work Disk**, drag files onto the disk's
  row, or use **Add Files…**. They appear on the Mac about a second later. Best for a handful of
  files; the Mac keeps the disk throughout.
- **Hand the whole disk over.** Choose **Open on This Computer…** and its contents open in a folder on
  your computer. **Show in Finder** opens it again. When you're done, choose **Put Back on the Mac**. The disk is on one side at a
  time, so both sides can write safely; there is no background sync. While it is on your
  computer, the Mac doesn't see it, and the Mac can't be deleted (put the disk back first, so its
  folder isn't deleted with the Mac).

Work Disks and Library copies use case-insensitive, non-journaled HFS+. File names up to 63
characters survive intact on your computer; Mac OS 9 may show a shortened name of at most 31
bytes.

**Names Mac OS can't store.** If a file or folder name contains CJK text, emoji or another
character MacRoman cannot store, SheepStation refuses the whole transfer before changing the disk
and quotes the characters to replace (shortening the name is not enough; use Western letters,
numbers or punctuation). If such a name appears during a hand-over, the unchanged disk returns to
the Mac and your folder is kept as **saved host changes**: rename it there and choose **Retry
Saved Changes**. SheepStation checks the disk is unchanged before retrying, so changes made on the
Mac since are never silently overwritten. Until then, Add Files, removing the disk and deleting
the Mac are blocked. **Discard Saved Changes** (after a warning) permanently deletes the saved
folder and leaves the disk as it is.

### Why did it say the Mac is using a file on this disk?

Because it is, and that is normal. Mac OS keeps files open without telling you (the Finder
updates its desktop database whenever it likes), so occasionally a copy or hand-over lands when
the disk cannot be taken away. Nothing is copied, changed or half-written. Close whatever is open
on the Mac and try again. SheepStation never forces it, because forcing it is how disks get
damaged.

### Does the `Unix` disk expose my whole Mac?

No. **Mac Settings → Shared Folders** shares only the folders you pick, and nothing is shared by
default. The volume is called `Unix` for historical reasons; it is not your whole disk.

- **Main shared folder (`Choose Shared Folder…`):** maps one host folder as the root of `Unix`.
  Change or disconnect it while the Mac is shut down.
- **More Shared Folders:** click **Add Shared Folder…** (read/write) or **Add
  Read-Only Folder…** to mount extra host folders inside `Unix` immediately while Mac OS 9 is
  running, and **Remove** to unmount them live.

Access is live, so use dedicated folders: changes and deletions on the Mac immediately affect the
files on your computer, and symlinks inside a shared folder may lead elsewhere. Ordinary data files
work; don't rely on Classic resource forks or Finder metadata surviving (use a Work Disk or a
read-only disc for resource-fork apps). Mac OS 9 cannot describe a file larger than about 2 GiB, so
such a file shows as locked and just under 2 GiB long, and the Mac can read only that first part of
it and cannot change it.

### How do I safely back up or restore a NewWorld Mac?

Shut the Mac down and open **Mac Settings → Storage & Recovery**. Before a backup, SheepStation
shows the disk's size, the space it really uses, your free space, the worst-case full-copy cost
and a 256 MiB safety reserve. It uses a fast copy-on-write clone when it can and makes a full copy
only after you confirm that plan; disks of 20 GiB or more get an extra warning.

Restore never overwrites the active disk in place: it backs up the current state first, checks the
backup, and switches over only when everything succeeds; otherwise the previous disk stays active.
The installer ISO is not part of backups. SheepStation keeps the newest five backups inside the
Mac's own folder, so export anything you need to keep longer. Details:
[Back up and restore](https://github.com/khawkins98/SheepStation/blob/main/SheepStation/README.md#back-up-and-restore).

### How do I move a Mac to another computer or uninstall SheepStation?

- **Move a Mac to another Apple Silicon Mac:** shut the Mac down, open **Machine → Show Files in
  Finder** in the SheepStation Library menu bar (or **Actions → Show Files**), and copy the
  `.sheepvm` folder to the new computer.
  Double-click the `.sheepvm` bundle there (or place it in your SheepStation Macs folder) to open
  it. Keep a separate copy of any external installer ISO or shared folders it references.
- **Uninstall SheepStation:** quit SheepStation, drag `SheepStation.app` from Applications to the
  Trash, and optionally remove your Macs folder, `~/Library/Application Support/SheepStation/`
  (caches, downloaded Ghostscript or UnClassic runtimes, and app settings), and
  `~/Documents/SheepStation Prints/`.

### SheepStation says my Mac's translated-code cache keeps refilling. What does that mean?

SheepStation translates the Mac's PowerPC code into native Apple Silicon code and keeps the result
in a cache, which is emptied and refilled when full. An occasional refill is normal. The notice
appears when it happens three or more times within ten minutes, which suggests your programs need
more room than the cache has, so the Mac may feel slower. Fresh installs normally never see it.

To try a bigger cache, turn on **Expert mode** in **SheepStation → Settings…**, shut the Mac
down, open **Mac Settings → Advanced**, and raise **JIT Cache Size** from the default 256 MB to
512 MB (in hand-edited prefs, `jitcachesize 512M`; for direct SheepShaver launches, in
`~/.sheepshaver_prefs`). The cache is mostly reserved address space, so a larger one costs little.
It is not guaranteed to fix a slowdown; the notice only reports how often the cache refilled.

### Why does Mac OS say my Date & Time preferences file is damaged?

It isn't. The message appears when no time zone is set, usually because Setup Assistant was
skipped. Open **Date & Time** in the Control Panels, click **Set Time Zone...** and choose your
city. With **Remember PRAM settings** on, it is kept across restarts.

### How does Virtual Memory work?

On Mac OS 9.2.2 with **Coherent Memory**, its own `v02.28` ROM and **128, 256, or 512 MB** (as well
as **768 MB**) of Mac Memory, Virtual Memory is supported and by default Mac OS's own **Memory**
control panel decides. Change it in **Mac Settings → Mac Memory → Virtual Memory** while the Mac is
shut down. It costs some extra host CPU (about 11% more host instructions, measured).

- **Follow Mac OS** (default): honours Mac OS's **Memory** control panel in the supported setup
  above (**128, 256, 512, or 768 MB**). Otherwise (**64 MB**, **1024 MB**, **New Classic**, or
  custom/older ROMs) Mac OS starts with Virtual Memory declined and loads extensions normally.
- **On**: honours the **Memory** control panel even with a non-`v02.28` ROM (at **256 MB**; **128,
  512, and 768 MB** need Mac OS 9.2.2's own `v02.28` ROM and **Coherent Memory**).
- **Off**: starts without Virtual Memory even if the **Memory** control panel asks for it.
- At **64 MB** and **1024 MB**, Virtual Memory is off only (**On** is unavailable, matching real
  1 GB Power Macs where Mac OS 9 disables Virtual Memory). Note that the in-guest **SheepStation
  Settings** slider stops at **512 MB**; choose **768 MB** or **1024 MB** in host **Mac Settings →
  Mac Memory**.

### What is System architecture (Coherent Memory vs New Classic)?

**Mac Settings → Advanced → System architecture** chooses how a Mac OS 9.2.2 Mac runs (shut down
first). Use **Coherent Memory** unless you are experimenting.

- **Coherent Memory** (default): runs the real Mac OS kernel and follows Mac OS's own page tables
  for every memory access, so Mac OS and the emulator always agree on where memory lives. This is
  the supported way to run Mac OS 9.2.2, including Virtual Memory at 128, 256, 512, or 768 MB (and
  64 MB or 1024 MB with Virtual Memory off).
- **New Classic** (experimental): replaces the kernel, Open Firmware and emulated devices with a
  lightweight host-side kernel, in the spirit of Apple's Classic environment. It starts quickly
  and needs an installed Mac OS 9.2.2 Mac at **256 MB** with Virtual Memory set to **Follow Mac
  OS** or **Off**. Limits: no ATI 3D acceleration, USB, CD drive or Mac OS Virtual Memory; only
  the system disk's first partition; shared folder and Internet (NAT) networking are experimental
  (VDE/AppleTalk and app-launched sessions are unverified); some apps still crash (including
  Photoshop 7.0.1); the clock can jitter; and it stops if Mac OS asks for something it doesn't
  provide yet.

New Classic changes are kept on the Mac's disk. Before each New Classic session SheepStation takes
an instant APFS snapshot (only the latest is kept); **Revert to before last New Classic session…**
restores it. You can switch back to **Coherent Memory** at any time while shut down. Details:
[System architecture](https://github.com/khawkins98/SheepStation/blob/main/SheepShaver/docs/USER-HANDBOOK.md#system-architecture).

### How do Remember PRAM settings and Reset PRAM work?

PRAM is the small memory where Mac OS keeps settings such as the highlight colour, startup disk,
sound and time zone. **Mac Settings → PRAM** controls it:

- **Remember PRAM settings** (on by default for eligible Mac OS 9.2.2 Macs with their own system
  disk and the `v02.28` ROM): keeps PRAM across Restart and quit, like a real Mac. An older Mac that
  never had it gets it at its next start, unless you chose **Off**, and SheepStation tells you once.
- **Off**: Mac OS forgets these settings at every restart, the clock can show 12:00 AM while the
  Mac sleeps (it is right again after waking), and SheepStation OS 9.3 cannot be installed. Your saved
  PRAM is kept and returns if you turn **Remember PRAM settings** back on.
- **Reset PRAM…** (while shut down): archives the saved PRAM and starts fresh from Mac OS factory
  defaults at the next start with **Remember PRAM settings** on. It doesn't change your disks or
  your **Remember PRAM settings** choice, and choosing it again resumes an interrupted reset. Mac
  OS may reapply some appearance settings from Preferences on disk.

More, including duplicating Macs and damaged PRAM:
[PRAM and NVRAM settings](https://github.com/khawkins98/SheepStation/blob/main/SheepShaver/docs/USER-HANDBOOK.md#pram-and-nvram-settings).

### How do VoiceOver and outSPOKEN 9.0 work with SheepStation?

SheepStation splits the launcher from the running guest display, so host macOS VoiceOver and
in-guest `outSPOKEN 9.0` cover different parts of the session (workflow notes adapted from
Edward Mendelson's [Mac OS 9 for macOS guide](https://mendelson.org/macos9osx.html) on
`macos9osx.html`):

- **VoiceOver across `SheepStation` vs `SheepStation Machine.app`:** `SheepStation` is the
  Library and Mac Settings app, built with native macOS WebKit controls that VoiceOver navigates
  directly. Starting a Mac opens its Classic Mac OS display in a separate `SheepStation Machine.app`
  helper window, where VoiceOver reads only the window frame, title, and host menu bar rather than
  Classic Mac OS controls inside the screen. Use `Cmd+Tab` (or **Open Mac** / **Bring Display to
  Front** in `SheepStation`) to switch between the two apps.
- **SDL3 input capture and hotkeys (`Ctrl`/`Opt`/`Cmd` + `F5`/`Return`/`Esc`):** When **Auto-Grab
  Mouse on Start** is off (default in **Mac Settings → Mouse & Keyboard**), clicking inside the
  guest window captures relative mouse input without forwarding that activation click. Switching
  apps (`Cmd+Tab`) or pressing `Ctrl+F5` (or your configured **Hotkey Modifier** + `F5`) releases
  capture. Your **Hotkey Modifier** (`Ctrl`, `Opt`, `Cmd`, `Ctrl+Opt`, `Ctrl+Cmd`, or `Opt+Cmd`)
  pairs with `F5` (release mouse), `Return` (toggle fullscreen), and `Esc` (exit fullscreen;
  emergency quit only in standalone direct launches). Because VoiceOver uses `Ctrl+Opt`, setting
  **Hotkey Modifier** to `Opt+Cmd` or `Cmd` avoids chord collisions (and **Swap Option/Command
  Keys** is available in the same pane).
- **`outSPOKEN 9.0` without a numeric keypad:** Inside Classic Mac OS, `outSPOKEN 9.0` reads
  Classic menus, dialogs, and text using Mac OS Speech Manager. Its default desktop keymap expects
  a physical numeric keypad; on a MacBook or compact keyboard without one, switch `outSPOKEN` to
  its **Laptop** / **PowerBook** keypad-free keyboard layout in `outSPOKEN` preferences so review
  commands work from the main keyboard.
- **Audio latency and overlapping speech:** Keep **Mac Settings → Sound** enabled so `outSPOKEN`
  speech can play; SheepStation caps its native audio stream queue at 45 ms to keep spoken
  feedback responsive. Because host VoiceOver and guest speech share macOS audio output, use
  **Mute Audio** (**Machine → Mute Audio** in the menu bar) or **Mute Sound** (in the Library's
  running Mac controls) to quiet guest audio temporarily without changing Mac OS 9's own sound
  settings.

### What is UnClassic, and how do I run Linux apps inside Mac OS 9?

**UnClassic** lets an installed **Mac OS 9.2.2** Mac (using **Coherent Memory** and its automatic
`v02.28` ROM) open modern Debian 13 ARM64 Linux applications—such as pre-installed Firefox and
Geany, plus GIMP and other Flathub apps installed on demand from **Software Center**—in ordinary
Classic Mac OS windows. The Linux runtime starts lazily on demand in the background and shuts
itself down after five minutes idle when no Linux app is open.

- Open **Mac Settings → UnClassic** (or **SheepStation → Settings…** via **Cmd+,**) and install the
  optional **UnClassic Linux Runtime** (~678 MiB / ~711 MB checksum-verified download; removable any
  time).
- Make sure the Mac has at least **128 MB** of **Mac Memory** (256 MB recommended), then switch
  **Enable UnClassic on this Mac** on while the Mac is shut down.
- Start the Mac and open the **UnClassic** volume on the desktop, then open **Software Center** to
  launch pre-installed apps, install additional Flathub apps, or add desktop shortcuts.

One UnClassic Mac runs at a time, and whole-machine snapshots and Finder Hibernate stay off while
UnClassic is enabled.

### Why does UnClassic need 128 MB of Mac Memory and share the CD slot?

- **128 MB minimum Mac Memory:** UnClassic renders and exchanges data with Linux apps alongside Mac
  OS 9.2.2, so SheepStation requires at least **128 MB** (**128, 256, 512, 768, or 1024 MB**) before
  UnClassic can be enabled.
- **Shared second disk slot:** When neither a CD/DVD image nor a **Removable Disk** is attached at
  startup, the **UnClassic** volume uses the second disk slot for that run. While it holds that
  slot, **Mac Settings → CD/DVD** shows **In use by UnClassic** and live **Insert Disc…**,
  **Software Library…**, **Guest Tools**, and **Guest Services** discs are unavailable—shut down the
  Mac first to attach a disc, or turn UnClassic off temporarily when installing Guest Tools. If you
  attach a CD or removable disk before startup, it takes the second slot instead, and any UnClassic
  app shortcuts already copied onto your startup disk still launch Linux apps normally.

### How do I right-click inside an UnClassic Linux app?

Classic Mac OS uses single-button mice, so hold **Control** and click (**Control+Click**) inside
a Linux app window when you need a context menu, and drag the window's bottom-right grow box to
resize it.

## Networking and secure websites

### Does networking work?

Yes. A new Coherent Mac OS 9.2.2 Mac uses **Internet (NAT)** and the **Apple GMAC** Ethernet card
by default; with DHCP on in Mac OS you can browse without typing any network addresses.

For an imported disk or a Mac that was disconnected, shut it down, choose **Internet (NAT)** in
**Mac Settings → Networking**, start it, and in **Apple menu → Control Panels → TCP/IP** set
**Connect via** to **Ethernet** and **Configure** to **Using DHCP Server**. Close the panel and
save if asked, then try an HTTP page by name. The same settings work with the optional
**SheepStation host-call Ethernet (experimental)** adapter on supported Macs. Step-by-step help:
[Connect Mac OS 9.2.2 to the internet](https://github.com/khawkins98/SheepStation/blob/main/SheepShaver/docs/USER-HANDBOOK.md#connect-mac-os-922-to-the-internet).

What we have tested:

- **Internet Explorer 5 loaded a real website,** FrogFind at `http://frogfind.de`.
- **A page from a local test server loads,** including after a Restart with Remember PRAM settings
  on (automated test; the server confirms it sent the page).
- **Host-call Ethernet resolved a fresh hostname** and IE5 displayed the page over NAT.
- **AppleTalk starts on Ethernet** when the Mac starts up with GMAC.

Limits:

- Other computers can't connect **to** your Mac: NAT has no inbound connections.
- NAT can't carry AppleTalk between Macs. Talking to another AppleTalk Mac hasn't been tested.
- General website compatibility isn't tested. For HTTPS, see
  [Can the Mac's web browsers open https:// sites?](#can-the-macs-web-browsers-open-https-sites).
- **VDE Bridge** (experimental) connects the Mac's Ethernet to a running VDE switch; **Mac
  Settings → Networking** shows the endpoint. For the usual default endpoint, install VDE (for
  example `brew install vde`), run `vde_switch -s /tmp/vde.ctl --nostdin` in Terminal and leave it
  open. If the running Mac reports a connection failure, start the switch or check the endpoint and
  its permissions, then shut down and start the Mac again.
- **New Classic** has experimental Internet (NAT) on command-line runs; VDE/AppleTalk and
  app-launched New Classic networking are unverified. Use **Coherent Memory** for supported
  networking.

To turn networking off, choose **None** in **Mac Settings → Networking**: the card stays in with
no cable, TCP/IP gives itself a 169.254.x.x address, and the Mac still starts normally.

For developers: removing the card from the command line (`--env NS_NW_GMAC=0`) and running the
local-server check (`make -C SheepShaver e2e-net-fetch-922`) are covered in the
[handbook](https://github.com/khawkins98/SheepStation/blob/main/SheepShaver/docs/USER-HANDBOOK.md#connect-mac-os-922-to-the-internet).

### Can the Mac's web browsers open https:// sites?

Yes, through **SheepSSL**, in Netscape Navigator 4.77 and Internet Explorer 5 on Mac OS 9.2.2.
Those browsers only speak SSL 3.0, which no modern site accepts, so SheepSSL connects to the site
for them, lets macOS check its certificate, and optionally simplifies modern HTML and WebP/AVIF
images into clean HTML 4 (with a one-click **View original** bar). You type the normal `https://`
address.

- **It's on by default** with **Internet (NAT)** networking (**Mac Settings → Networking**).
- **Install the certificate once per browser:** **Insert Guest Tools**, then open **Secure Web
  Certificate** and double-click **Install Certificate**.
- It is experimental: complex modern web apps can still fail in browsers this old (use
  [UnClassic](#what-is-unclassic-and-how-do-i-run-linux-apps-inside-mac-os-9) for modern Firefox),
  and only secure web pages are covered, not secure mail.

Step-by-step setup, every limit and troubleshooting:
[Secure websites (SheepSSL)](https://github.com/khawkins98/SheepStation/blob/main/SheepShaver/docs/USER-HANDBOOK.md#secure-websites-sheepssl).

### Why does Internet Explorer keep asking for a certificate password?

Internet Explorer 5 protects its certificate store with a password. It asks three times when you
install the SheepStation certificate (set, confirm, add), then once per launch the first time it
opens a secure page. You can leave the password empty and click **OK**. SheepStation can't turn
this prompt off.

### Why does the padlock show a SheepStation certificate instead of the site's?

Because the browser's secure connection is to SheepStation, which makes the real connection to the
site and has macOS check its certificate. If macOS refuses the site, you get a SheepStation page
instead. That page also shows a closed padlock, so read the page, not the padlock.

### A secure site shows a SheepStation page instead. What happened?

- **This site could not be verified:** macOS didn't trust the site's certificate (for example it
  had expired, or named a different site). There is deliberately no way to continue.
- **This site could not be reached:** SheepStation couldn't connect to the site (try again later),
  or refused an invalid hostname, such as one with an underscore (`_`), without retrying.

Either way the page says **No request was sent to the site**, so nothing you typed reached it.

### How do I turn SheepSSL off?

Shut the Mac down, open **Mac Settings → Networking**, and set **SheepSSL secure web
(experimental)** to **Off**. From the next start, secure connections go straight to the site and
Navigator and IE5 can no longer open modern `https://` sites. Direct command-line launches can use
`sheepssl off` (or `sheepssl false`) in prefs, or `NS_SHEEPSSL=0`.

### Can I print from Mac OS 9 to PDF or a macOS printer?

Yes. When Networking is set to **Internet (NAT)** and **SheepStation PDF printer** is **On**
(the default in **Mac Settings → Networking**), SheepStation intercepts LPR print jobs sent to
`10.0.2.2:515` in-process (without binding a host port), converts the guest's PostScript using
Ghostscript (`gs -dSAFER`), and saves the PDF into your chosen prints folder (default:
`~/Documents/SheepStation Prints/`).

- **One-step guest setup:** start Mac OS 9.2.2, choose **Insert Guest Tools**, and run
  **Setup Guest Tools** (or open **SheepStation Printer** and double-click **Setup Printer**).
  That installs the **SheepStation PDF** PPD, creates the **SheepStation PDF** desktop printer,
  makes it the default printer, and offers **Print Test Page** — no Chooser or Desktop Printer
  Utility required.
- **Direct macOS printing (CUPS):** click **Print…** on the finished print notification to open
  **Print to macOS Printer** and forward the job straight to your **System Default Printer** or any
  configured macOS CUPS printer.
- **Ghostscript (`gs`) PDF conversion:** SheepStation uses a system `gs` if one is already on
  your Mac (for example via `brew install ghostscript`), or you can click **Install PDF Converter**
  in **Mac Settings → Networking** (or from a PostScript print notification) to download a
  standalone ~12 MB Ghostscript converter on demand into
  `~/Library/Application Support/SheepStation/tools/ghostscript/` (SHA-256 verified, AGPL-3.0,
  removable in one click). Neither is bundled inside `SheepStation.app`, and if neither is
  installed SheepStation still saves the raw PostScript job as a `.ps` file.
- **Optional auto-open:** turn on **Open in Preview after printing** in **Mac Settings →
  Networking** to open finished PDFs automatically.
- **Scope:** requires **Internet (NAT)**. VDE Bridge and **None** networking do not expose the
  in-process printer.

## Where to get more help

Choose **Help → Create Bug Report…** (or **Create Bug Report…** in the selected Mac's **Actions**
menu) to save a ZIP in the Mac's VM folder for attaching to an issue. Open-source license notices
for bundled components are readable offline anytime in SheepStation's Library menu bar under
**Help → Third-Party Acknowledgements…**.
SheepStation replaces absolute paths in the copied profile and
prefs with `<redacted-path>` (including media paths and filenames), masks the emulator path, and
looks for recognised paths in the boot log, graphics summary, inspector snapshot and other text.
Your original profile, prefs and logs are not changed.

**Copy Summary**, in the same **Actions** menu, copies just the app and macOS versions and the Mac's
Mac OS target, graphics and memory, ready to paste into an issue. It leaves out file paths, logs,
pictures and the Mac's name.

**Review the whole ZIP before attaching it.** Paths it doesn't recognise, escaped or encoded paths,
VM and volume labels, other log content, and anything visible in screenshots can still reveal
personal information. Logs opened through **Machine → Show Files in Finder** in SheepStation's
Library menu bar (or **Actions → Show Files**) or a `sheep boot` run directory are the
unredacted originals, so remove personal information from any copy you share. Exactly what is
masked:
[Bug reports and personal information](https://github.com/khawkins98/SheepStation/blob/main/SheepShaver/docs/USER-HANDBOOK.md#bug-reports-and-personal-information).

- [E-Maculation Setup Guide](https://www.emaculation.com) and
  [Forum](https://www.emaculation.com/forum) — general classic Mac emulation help.
- [Macintosh Garden](https://macintoshgarden.org) and
  [Infinite Mac](https://infinitemac.org) — classic Mac software and quick-start images.
- [68k MLA Community](https://68kmla.org) — classic Mac hardware/software community.
- [SheepStation issues on GitHub](https://github.com/khawkins98/SheepStation/issues) — to report a
  bug or request a feature.
