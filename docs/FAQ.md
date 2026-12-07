# Frequently Asked Questions

User-facing questions about running SheepStation. This file is rendered into the app's Help
panel, which strips this heading and paragraph before displaying it (see
`stripDocumentPreamble` in `SheepStation/src/shared/escape.ts`) -- so anything written below
here is read by users, and anything written here is not.

## Installing and setting up a Mac

### Which Mac OS version should I use?

Use **universal Mac OS 9.2.2**. SheepStation is designed around thin, fast emulation on Apple Silicon,
guest execution optimizations and ATI graphics for that release. SheepStation reads the exact
supported ROM from your installer, so you do not need a separate ROM file, and it picks the
recommended settings for you.

Older Classic Mac OS releases (System 7.5 to Mac OS 9.0.4) are under **Advanced: older Mac OS releases
(less tested)** on **Select a Setup Method** in the New Mac window. They are **less tested**: they
have worked well in testing, but setup guidance, defaults and product testing focus on 9.2.2, so your
mileage may vary. There is no scheduled removal.

If broad compatibility through a conventional full-machine model is your priority, consider
[QEMU](https://www.qemu.org/docs/master/system/ppc/powermac.html). SheepStation focuses on an optimized
9.2.2 experience; this is a choice of approach, not a measured speed comparison.

### Where do I get the Mac OS 9.2.2 installer?

SheepStation needs a disc image of the **universal Mac OS 9.2.2 install CD** (`.iso`, `.toast`,
`.cdr` or `.dmg`). Apple no longer offers it, and SheepStation cannot include it. You do not need a
separate ROM file: SheepStation reads the ROM from the installer and checks it before creating
anything.

- **If you own the CD**, make an image of it with Disk Utility (File → New Image → Image from the
  CD, Format "DVD/CD master") and choose the resulting `.cdr` file.
- **If you download a copy**, software-preservation archives often carry it as "Mac OS 9.2.2
  Universal". Copies differ, so check it before use. The 2013 "MacOS9Lives" edition and CDs made
  for one specific Mac model carry a different ROM and are refused.

You are responsible for having the right to use the software you supply. The
[installer guide](https://github.com/khawkins98/sheepstation/blob/main/docs/INSTALLER-MEDIA.md) names
the exact accepted image and how to check one.

### The installer says "This program cannot update the hard disk drivers... the disk has been formatted with a non-Apple disk utility." Is that a bug?

No. SheepStation uses its own clean-room ATA driver, so the Installer correctly declines to replace it
with an Apple-branded driver. **Click Continue:** installation proceeds, and the required driver remains.

### I attached a fresh/blank disk and got "This disk is unreadable by this Computer. Do you want to initialize the disk?" — is that right?

Yes, if Mac OS shows it: click **Initialize**, choose a name and format (Mac OS Standard is fine
for 9.x), then install. A completely blank system disk, which is what a SheepStation Fresh Install
creates when it cannot pre-format one, gets no prompt at all; initialize it with Drive Setup as
described in [Initializing a blank system disk](#initializing-a-blank-system-disk).

### Can I attach a floppy disk, Zip disk, or USB storage?

SheepStation imports a writable ATA/APM HFS image for an installed NewWorld Mac. It verifies and
copies the image into the Mac's bundle, leaving the source untouched; Mac OS sees the copy as
removable ATA media. Shut down before importing, reconnecting, or disconnecting it.

This is generic removable ATA media, not emulated Zip, USB Mass Storage, or floppy hardware. Those
period-specific transports remain planned in
[issue #456](https://github.com/khawkins98/NewSheep/issues/456). Optical media and a removable ATA
disk are mutually exclusive because both currently occupy ATA device 1.

### What are "Old World" and "New World"?

They're two different emulated hardware generations:
- **Old World** covers System 7.5 through Mac OS 9.0.4, using a classic Power Macintosh
  ROM you supply yourself and a writable disk you create or bring.
- **New World** targets a Power Mac G4 (AGP Graphics, codenamed "Sawtooth", model
  identifier `PowerMac3,1`) using the supported universal Mac OS 9.2.2 install path.
  SheepStation reads the supported ROM from your selected boot CD or system disk, so
  you do not need a separate ROM file. An explicit supported ROM override is optional.
  Apple ROMs and Mac OS media are not bundled.

New World is NOT the earlier Blue & White G3 — that machine (`PowerMac1,1`, "Yosemite")
used a different I/O controller generation. If you're not sure which you need: pick New
World for the recommended Mac OS 9.2.2 setup. Older releases are available but less tested.

## Installing onto a fresh disk

### Initializing a blank system disk

SheepStation normally prepares the new system disk from your own 9.2.2 installer, so it needs no
initializing, and **Review Your Mac** says the disk is **ready to install**. If that preparation
was not possible (for example, an installer other than the universal 9.2.2 one), SheepStation
creates a blank disk instead, marks it **(unformatted)** on **Review Your Mac**, and shows this
guidance in the Console.

Mac OS does **not** ask to initialize a blank system disk. It boots to the installer's Finder
with only the CD on the desktop. Initialize the disk yourself before installing:

1. Open the Mac OS 9.2.2 CD → Utilities → Drive Setup, select the `<not initialized>` drive and
   click **Initialize**. (Drive Setup lists it as an ATA drive on bus 0, ID 1; the CD is the
   ATAPI drive on bus 0, ID 0.)
2. Accept the default format and name, and confirm.
3. Quit Drive Setup, open the installer, and choose the newly initialized disk as the destination.

Only initialize the new, blank disk. The installer disc is read-only and is not changed.

### How do I boot an installer ISO and install onto a new disk?

When creating a new Mac, choose your installer ISO on **Choose Your Mac OS Installer**. SheepStation
creates a new disk to install onto: 4 GiB unless you pick another **Disk size** (see below). It
checks that the installer can go in the new Mac's CD drive, read-only, and that your Mac has
enough free space for the new disk. Your installer
file is never changed, and it is never copied onto that disk.

Once Setup finishes, choose **Special → Shut Down** inside Mac OS. In SheepStation, choose
**Eject Installer CD…** (or **Actions → Finish Installation…**), then choose **Eject CD & Start Mac**. The installed system starts automatically. SheepStation shows **Installation complete** once Mac OS 9.2.2
has reached the Finder desktop from its own disk.

If the installed system does not start, choose **Boot Installer Again** to repair it. If you
moved the installer file, choose **Mac Settings → Storage & Recovery → Choose Another Installer…**
(or **Choose Installer for Next Start…** if none is selected). Your system disk is kept.

### How big can the system disk be, and why is there a limit?

On **Choose Your Mac OS Installer**, Fresh Install offers a **Disk size** of 2, 4, 8, 16 or 32 GiB
(4 GiB by default). The disk file is sparse: it starts small and grows only as Mac OS writes to
it, so a larger size costs host space only once you fill it. SheepStation still checks that your
Mac has room for the full size, so a nearly full drive cannot run out mid-install.

32 GiB is the largest size SheepStation has **tested**, not a Mac OS or emulator limit. Each size
offered was prepared, installed onto and started up to the Finder in testing ([#2646](https://github.com/khawkins98/NewSheep/issues/2646)). The
emulated drive can address up to 128 GiB, and Mac OS 9.2.2's HFS+ format goes far beyond that.
You may have read that Mac OS 9 must start up from the first 8 GB of a disk. That rule comes
from the firmware of some early real New World Macs. It has not shown up in SheepStation, whose
startup path does not use that firmware: the 16 and 32 GiB disks installed and started up to
the Finder.

If a Mac wasn't shut down cleanly, Mac OS checks its disk at the next startup, which takes a
little longer.

For more room, add a **Work Disk** (**Mac Settings → Drive 2 · Work Disk**) of up to 8,000 MB
for your files and apps. An existing Mac's system disk cannot be resized.

### What does “Import SheepShaver” import? How do I bring a disk image?

**File → Import SheepShaver Settings…** imports a SheepShaver preferences file, not a `.dsk` or ISO.
To bring an installed system disk, choose **New Mac… → Use an existing Mac OS system disk**.
For an installer ISO, choose **New Mac… → Install Mac OS onto a new Mac**.

- Mac OS 9.2.2 **Fresh Install** keeps the installer ISO read-only and creates a writable
  system disk that belongs to the new Mac, named after it (see below).
- Mac OS 9.2.2 **Import Existing System Disk** accepts a writable bootable ATA/APM disk with
  `Apple_Driver_ATA`, shows logical/allocated/available/worst-case capacity before copying, and
  creates a verified managed `system.dsk`. The selected source is never attached to the emulator
  and must remain byte-identical. Optical media, bare HFS, locked masters, and malformed maps are
  refused. The copy is accepted only after it starts Mac OS 9.2.2 up to the Finder desktop.
- Older Mac OS (Advanced) **Use Existing** attaches the selected disk directly, so guest writes change that file.

### Why is my Mac's disk called "My Mac.dsk" and its volume "My Mac"?

A **Fresh Install** names its system disk after the Mac you create ([#2653](https://github.com/khawkins98/NewSheep/issues/2653)): the file inside the
`.sheepvm` bundle (for example `My Mac.dsk`) and, when SheepStation pre-formats the disk, the
Mac OS volume you see on the desktop.

- The volume name follows Mac OS rules: at most 27 characters, no `:`, and only characters Mac OS 9
  can show. A `:` or `/` between words is dropped (`Ken's Test: Mac 9` becomes `Ken's Test Mac 9`),
  other unsupported characters such as emoji are left out, and a name with nothing usable left
  becomes `Macintosh HD`. A blank disk (the fallback) is named in Drive Setup when you initialize it.
- The file name keeps the Mac's name but replaces `/` and `:`, drops leading dots, and is cut at
  64 characters. A name with nothing usable left, or one the bundle already uses (such as
  `Exchange`), gives `system.dsk`.
- **Renaming a Mac later does not rename its disk file or its volume.** Rename the volume in the
  Finder if you want them to match; leave the file's name alone, because the Mac's settings record
  it.
- Macs created before this change, and imported system disks, keep `system.dsk`.

### What happens when I choose Restart?

On supported Mac OS 9.2.2 Macs (New World, Coherent Memory), **Special → Restart** inside Mac OS
(or **Power… → Restart** in the Console / **Machine → Restart**) performs a warm restart inside
the same running emulator process. The Console window stays open without closing or
reconnecting while memory, disks, and emulated hardware reset to power-on state and start up
again cleanly, keeping PRAM settings when **Remember PRAM settings** is on. Older **Old World**
Macs and **New Classic** shut down cleanly on Restart so you can start them again.

After a fresh 9.2.2 install, finish or quit Setup Assistant first; otherwise it may block Restart.

### Why doesn't the Mac beep when I shut it down from SheepStation?

When you click **Shut Down** (or **Restart**) in SheepStation or the Console, the host delivers
an ADB Power key event (`0x7f`) to the guest. In Classic Mac OS, the physical Power key summons
the *"Are you sure you want to shut down your computer now?"* confirmation dialog, and Mac OS
plays the System Alert Sound (Apple's default "Simple Beep") when that dialog appears. The
emulator then confirms the dialog for you.

Since [#2561](https://github.com/khawkins98/NewSheep/issues/2561) the emulator silences its own audio output while it handles that dialog, so an
automated Shut Down or Restart is quiet, like **Special → Shut Down** on a real Mac. Your Mac
OS sound settings, including a mute you set yourself, are not changed. To hear the alert, launch
with `NS_QUIET_SHUTDOWN=0` (a developer setting, not an app option).

### Do I need to set boot flags for a normal NewWorld Mac?

No. SheepStation selects the Mac OS 9.2.2 machine contract, native storage path, and Rage 128 Pro
Ps display (or Standard Display if you choose it). Normal Start enables no investigation traces or
watchdogs.

- **Mac Settings…** (per Mac) covers Mac Name, Mac Memory (RAM and Virtual Memory), Drive 1 ·
  System Disk, Drive 2 · Work Disk, CD/DVD, Shared Folders, Mouse & Keyboard, Networking, Sound,
  Display, PRAM, Storage & Recovery, ROM & Compatibility, and Advanced (plus Diagnostics when
  Expert mode is on).
- **SheepStation → Settings…** (app-wide) covers the Emulator engine (choosing or returning to
  the built-in SheepShaver build and clearing quarantine), Expert mode (which reveals Diagnostics,
  JIT Cache Size, expert emulator settings, the Inspector, and **Host Runs…** in the Mac List),
  where your Macs are kept, and Downloaded software (viewing or emptying the staged cache).

Raw `NS_*` variables are developer diagnostics.

### Does the `Unix` disk expose my whole Mac?

No. **Mac Settings → Shared Folders → Choose Shared Folder…** exposes only the folder you explicitly
select, and it is disconnected by default. The guest calls the volume `Unix` for historical ExtFS
compatibility; that name does not mean the host root filesystem is mounted.

This is live access, so use a dedicated folder: guest edits and deletes immediately affect its host
files, and symlinks inside it may lead elsewhere. Change or disconnect it only while the Mac is
shut down. Ordinary data files are supported; do not rely on Classic resource forks or Finder metadata
surviving this path.

### How do I safely back up or restore a NewWorld Mac?

Shut the Mac down, then choose **Mac Settings → Storage & Recovery**. Before backup, SheepStation shows
logical size, actual filesystem allocation, available host space, the worst-case full-copy cost,
and a 256 MiB safety reserve. It prefers a fast copy-on-write clone but only falls back to a full
copy after that capacity plan is confirmed; disks of 20 GiB or more receive an extra warning.

Restore never overwrites the active disk in place. It first makes a rollback backup of the current
state, verifies the selected backup and its matching startup role, stages a new disk generation, and
only then records the change. If validation or commit fails, the previous disk stays active.
The installer ISO is not part of these backups. SheepStation retains the newest five managed backups
inside the Mac's own folder, so export anything you need to keep longer.

## Running and managing Macs

### A Mac says it's running, but I can't find or bring back its window.

Use the **Open Mac** button (or the Mac's **Actions** menu). If the window still doesn't come
forward, it may be on a different macOS Space/Desktop — check Mission Control, or use
Cmd-Tab to cycle to it directly.

### How do I stop a Mac that's stuck or unresponsive?

Use **Force Stop** in the Mac's **Actions** menu when normal shutdown cannot work. It terminates the
emulator after a short diagnostic-cleanup grace period, so unsaved guest changes are lost.

### How do I add software to a Mac?

After installing Mac OS 9, open **Software Library…** from the Mac window's
**Devices → Optical Drive → Software Library…** menu (or the top toolbar's **Devices** menu). It
prepares freeware and demo classics; titles available only from their source open that page and the
Library says so first.

You can also add your own software: use **Insert Disc…** (or **Insert Folder…**) in the same
**Devices → Optical Drive** menu or **Mac Settings → CD/DVD** to pick a disc image, folder, or archive from
your Mac, or just drag one onto the Console window. SheepStation unpacks it and mounts it as a
disc, which then shows up on the guest Mac's own desktop.

Library titles are writable copies by default. To run a title as published, untick
**Keep what I do with these titles** before fetching it. SheepStation always preserves the original download.

### SheepStation says my Mac's translated-code cache keeps refilling. What does that mean?

SheepStation speeds up your Mac by translating its PowerPC code into native Apple Silicon code and
keeping the result in a cache. When the cache fills it is emptied and refilled. An occasional
refill is normal and cheap, so a single message in a long session is nothing to act on. The notice
appears when this happens three or more times within ten minutes, which suggests the programs you
are running need more room than the cache has, so the Mac keeps re-translating code and may feel
slower. Fresh installs normally never see it.

To try a bigger cache, turn on **Expert mode** in **SheepStation → Settings…** (JIT Cache Size is
an expert control), shut the Mac down, open **Mac Settings → Advanced**, and raise
**JIT Cache Size** (the default is 256 MB; try 512 MB). If you edit preferences by hand, set
`jitcachesize 512M` in the Mac's prefs (or `~/.sheepshaver_prefs` when launching SheepShaver
directly). The cache is mostly reserved address space, not memory the Mac uses up front, so a
larger size costs little on most machines. It is not guaranteed to fix a slowdown; the notice only
reports how often the cache refilled.

### What is a Work Disk?

A Work Disk is a persistent second hard drive. Choose
**Mac Settings → Drive 2 · Work Disk → Create Work Disk…**, name and size it, and it appears on the desktop. It works alongside
a mounted disc. SheepStation creates one only when you ask.

### How do I move files between my computer and a Mac's Work Disk?

Choose the route that fits the task.

**Drop files on it.** Open **Mac Settings → Drive 2 · Work Disk** and drag files from
your computer onto the disk's row, or use **Add Files…**. They show up on the Mac about a second later. This is
the quick way for a handful of files, and the Mac keeps the disk throughout.

**Hand the whole disk over.** Choose **Open on This Mac…** and the disk's contents open in
a folder on your computer, where you can work with them normally. When you're done, choose
**Put Back on the Mac**.

**A handed-over disk is absent from the Mac** until you put it back. It is on one machine at a
time, which allows both sides to write safely; there is no background-synced folder.

Writable Work Disks and Library copies use case-insensitive, non-journaled HFS+. SheepStation
keeps the host filename intact through the measured 63-character boundary. Mac OS 9 may display
a derived name of at most 31 bytes.

If a file or folder name contains CJK text, emoji, or another character MacRoman cannot
store, SheepStation refuses the whole transfer before changing the disk. The message quotes the
exact character or characters to replace. Shortening is not enough: rename those characters using
MacRoman-compatible Western letters, numbers, or punctuation. If the name appeared between the
preview and Put Back, the unchanged disk returns to the Mac and the host folder is preserved as
**saved host changes**; rename it there and choose **Retry Saved Changes**.
SheepStation verifies the exact disk baseline before retry writes anything, so changes made on the
Mac after re-presentation are never silently overwritten. Add Files, disk removal, and Mac deletion
remain blocked while saved changes exist. If you do not want them, choose **Discard Saved Changes**
and confirm the warning; this permanently deletes the saved host folder but leaves the current disk
unchanged. Mac deletion is also blocked while a disk is on this computer; put it back first so its
host folder cannot be deleted with the Mac.

### Why did it say the Mac is using a file on this disk?

Because it is, and that is normal. Mac OS keeps files open on a disk without telling you —
the Finder writes to its own desktop database whenever it feels like it — so occasionally a
copy or a hand-over lands at a moment when the disk cannot be taken away.

Nothing happens when this comes up: no file is copied, nothing is changed, and nothing is
half-written. Close whatever is open on the Mac (or quit the application using it) and try
again. SheepStation will never force it, because forcing it is how a disk gets damaged.

### Why does Mac OS say my Date & Time preferences file is damaged?

It isn't damaged. The warning appears when the Mac has no time zone set yet, usually because
Setup Assistant was skipped. Open **Date & Time** in the Control Panels, click **Set Time
Zone...** and choose your city. With **Remember PRAM settings** on, the time zone is kept across
restarts. Details are in [#2791](https://github.com/khawkins98/NewSheep/issues/2791).

### How does Virtual Memory work?

Virtual Memory is a supported Mac OS 9.2.2 feature on **Coherent Memory** with Mac OS 9.2.2's
`v02.28` ROM at **128, 256, or 512 MB** of Mac Memory (**Mac Settings → Mac Memory → Virtual
Memory**; shut down the Mac before changing it). It uses some extra host CPU (about 11% more host
instructions, measured).

- **Follow Mac OS** (default): honours the setting in Mac OS's own **Memory** control panel when
  the Mac uses **Coherent Memory**, the `v02.28` ROM, and **128, 256, or 512 MB** of RAM. Outside
  that setup (**64 MB**, **New Classic**, or custom/older ROMs), Mac OS starts with Virtual Memory
  declined and loads extensions normally.
- **On**: honours Mac OS's **Memory** control panel even with a non-`v02.28` ROM (at **256 MB**;
  **128 and 512 MB** require Mac OS 9.2.2's own `v02.28` ROM and **Coherent Memory**).
- **Off**: starts Mac OS without Virtual Memory even if its **Memory** control panel asks for it.
- **64 MB vs 128–512 MB:** **64 MB** keeps Virtual Memory off only (**On** is unavailable). Choose
  **128, 256, or 512 MB** with **Coherent Memory** to use Virtual Memory.

### What is System architecture (Coherent Memory vs New Classic)?

On Mac OS 9.2.2 Macs, **Mac Settings → Advanced → System architecture** lets you choose how the
Mac runs (shut down before changing it):

- **Coherent Memory** (default): runs the real Mac OS kernel and translates every memory access
  through Mac OS's own page tables, so Mac OS and the emulator always agree on where memory lives.
  This is the supported way to run Mac OS 9.2.2, including Virtual Memory at 128, 256, or 512 MB.
- **New Classic** (experimental): replaces the kernel, Open Firmware, and emulated devices with a
  lightweight host-side kernel in the spirit of Apple's Classic environment. It starts quickly,
  requires an installed Mac OS 9.2.2 Mac at **256 MB** with Virtual Memory set to **Follow Mac
  OS** or **Off**, and has known limits: no ATI 3D acceleration, USB, CD drive, or Mac OS Virtual
  Memory; only the first partition of the system disk; shared folder and Internet (NAT) networking
  are experimental (VDE/AppleTalk and app-launched sessions are unverified); some apps still crash
  (including Photoshop 7.0.1); the clock can jitter; and it stops if Mac OS asks for something it
  does not provide yet.

Changes made in **New Classic** are kept on this Mac's disk. Before each New Classic session
starts, SheepStation takes an instant APFS snapshot of the disk (holding only the state right
before the last New Classic session); **Revert to before last New Classic session…** restores that
snapshot, and you can switch back to **Coherent Memory** at any time while shut down.

### How do Remember PRAM settings and Reset PRAM work?

PRAM is the small memory where Mac OS keeps settings such as the highlight colour, startup disk,
sound, and date/time zone. **Mac Settings → PRAM** controls how it is saved:

- **Remember PRAM settings** (on by default for eligible Mac OS 9.2.2 Macs with their own system
  disk and the `v02.28` ROM): keeps PRAM settings across Restart and quit, like a real Mac.
- **Off**: falls back to standard PRAM settings that do not persist the way a real Mac's PRAM
  does, while keeping your saved PRAM intact so it returns if you turn **Remember PRAM settings**
  back on.
- **Reset PRAM…** (available while shut down): archives the Mac's saved PRAM and starts fresh
  from Mac OS factory defaults on the next start with **Remember PRAM settings** on. It does not
  change your disks or your **Remember PRAM settings** choice, and choosing it again resumes an
  interrupted reset. Mac OS may reapply some appearance settings from Preferences on disk.

### Does networking work?

Yes. A new Coherent Mac OS 9.2.2 Mac defaults to **Internet (NAT)** and the **Apple GMAC**
Ethernet adapter. With DHCP enabled in the guest, you can start browsing without typing an IP
address, router, or DNS server.

For an imported disk or a Mac that was previously disconnected, shut down the guest and select
**Internet (NAT)** in the launcher’s **Mac Settings → Networking**. Start the guest and open
**Apple menu → Control Panels → TCP/IP**. Choose **Ethernet** under **Connect via** and **Using
DHCP Server** under **Configure**, then close the panel and save if asked. Try an HTTP page by
hostname. The same settings work with the optional **SheepStation host-call Ethernet (experimental)**
adapter on supported Macs.

What we have tested:
- **Internet Explorer 5 loaded a real website,** FrogFind at `http://frogfind.de`
  ([test result](https://github.com/khawkins98/NewSheep/issues/2670#issuecomment-6462781284)).
  Its search was unavailable when we tried, because the site had hit its usage limit.
- **A page from a local test server loads,** including after a Restart with Remember PRAM
  settings on. An automated test checks this, and the server confirms it sent the page.
- **Host-call Ethernet resolved a fresh hostname** and IE5 displayed the matching page over NAT.
- **AppleTalk starts on Ethernet** when the Mac starts up with GMAC.

Limits:
- Other computers can't connect *to* your Mac. NAT has no inbound connections.
- NAT can't carry AppleTalk between Macs. Talking to another AppleTalk Mac hasn't been tested.
- General website compatibility isn't tested. See [the SheepSSL setup](#can-the-macs-web-browsers-open-https-sites)
  for HTTPS in supported browsers.
- **VDE Bridge** connects the guest's Ethernet to a running VDE switch and is experimental.
  **Mac Settings → Networking** shows the endpoint. Use a switch already running there, or
  run your own. Homebrew's `brew install vde` is one way to get `vde_switch`. For the usual
  default endpoint, run `vde_switch -s /tmp/vde.ctl --nostdin` in Terminal and leave it open.
  If the Console reports a connection failure, start the switch or check the configured endpoint
  and its permissions, then shut down and start the Mac again.
- **New Classic** supports experimental Internet (NAT) Ethernet on command-line runs,
  while VDE/AppleTalk and app-launched New Classic networking remain unverified; use **Coherent
  Memory** for supported networking.

To turn networking off, choose **None** in **Mac Settings → Networking**. The card stays in the Mac with
no cable. TCP/IP then gives itself a 169.254.x.x address, and the Mac still starts up normally
(tested once). From the command line, `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_NW_GMAC=0` removes the card entirely.

For developers: the local-server test is `make -C SheepShaver e2e-net-fetch-922` ([#2691](https://github.com/khawkins98/NewSheep/issues/2691), [#2776](https://github.com/khawkins98/NewSheep/issues/2776)).
The AppleTalk finding is [#2790](https://github.com/khawkins98/NewSheep/issues/2790). The design and evidence are in
[#2670](https://github.com/khawkins98/NewSheep/issues/2670) (closed).

### Can the Mac's web browsers open https:// sites?

Yes, with **SheepSSL**, in Netscape Navigator 4.77 and Internet Explorer 5 on Mac OS 9.2.2.
Those browsers only speak SSL 3.0, which no modern site accepts. SheepSSL answers them on your
computer, opens its own modern connection to the real site, and lets macOS check the site's
certificate before passing the page back. You type the site's normal `https://` address.

Under **Mac Settings → Networking → SheepSSL secure web (experimental)**, the setting has three
choices: **Automatic (default)**, **On**, and **Off**. **Automatic** follows SheepStation's
built-in default, which is **on** by default in release builds, so both new and existing
Macs use SheepSSL automatically unless you set **Off**. It works only with **Internet (NAT)**
networking.

Each browser needs the SheepStation certificate installed once: while the Mac is running with an
empty CD/DVD drive, choose **Insert Guest Tools** (in the Mac window's **Devices → Optical Drive**
menu or toolbar, or **Mac Settings → CD/DVD**), open **SheepStation Guest Tools** → **Secure Web Certificate**, and
double-click **Install Certificate**; or open `http://10.0.2.2:4430/` (or
`http://10.0.2.2:4430/sheepssl-ca.crt`) inside the Mac and follow the steps there. Plain `http://`
sites are unaffected.

Many modern pages still won't look right, because these browsers predate most of today's web.
SheepSSL escapes non-ASCII characters in bridged HTTPS stylesheets automatically so UTF-8
stylesheets don't trigger a Navigator 4.77 crash, though modern layouts and scripts still
often break. Secure mail and other non-web secure connections are not covered (port 443 only), and
hostnames containing underscores (`_`) are refused (`bad-host` / `io:bad-host`, no retry).

### Why does Internet Explorer keep asking for a certificate password?

Internet Explorer 5 protects its certificate store with a password. When you install the
SheepStation certificate it asks three times (set, confirm, add), and after that once per launch,
the first time it opens a secure page. You can leave the password empty and click **OK**.
SheepStation can't turn this prompt off.

### Why does the padlock show a SheepStation certificate instead of the site's?

Because the browser's secure connection is to SheepStation, not to the site. SheepStation makes
the real connection to the site and macOS checks its certificate. If macOS refuses the site, you
never see it: you get a SheepStation page instead. That error page shows a closed padlock too,
so read the page rather than the padlock.

### A secure site shows a SheepStation page instead. What happened?

**This site could not be verified** means macOS didn't trust the site's certificate (for example
it had expired, or named a different site). There's deliberately no way to continue. **This site
could not be reached** means SheepStation couldn't open a connection to the site (try again
later), or refused an invalid hostname such as one containing an underscore (`_`), which fails
closed without retrying. In both cases the page says **No request was sent to the site**, so
nothing you typed reached it.

### How do I turn SheepSSL off?

Shut the Mac down, open **Mac Settings → Networking**, and set **SheepSSL secure web
(experimental)** to **Off**. It takes effect the next time the Mac starts. Secure connections then
go straight to the site, and Navigator and IE5 can no longer open modern `https://` sites. Direct
command-line launches can use `sheepssl off` (or `sheepssl false`) in prefs, or `NS_SHEEPSSL=0`.

## Where to get more help

Choose **Create Bug Report…** from Help or the selected Mac's actions to save a
ZIP in the Mac's VM folder. SheepStation substitutes `<redacted-path>` for
absolute Unix paths in the exported profile and prefs values, including media
paths and their filenames. The source profile, prefs and logs stay intact.

The report also masks the emulator path and looks for literal paths in the
boot log, graphics summary, inspector snapshot and other free-form text. It
recognizes paths from the profile and prefs, the current home, VM and run folders,
and conventional host roots such as `/Users`, `/Volumes` and `/private`. It
masks a complete configured filename even when it contains quote or bracket
characters. Quotes, parentheses, angle brackets, square brackets and braces
can frame a value. For other framed filenames, the first closing character
ends the value. If an unquoted filename could continue after a space or
punctuation, masking can extend to the end of the line. Web URLs keep their
internal semicolons and end at their surrounding frame. A file-open warning
can still show a recognized system error such as `Permission denied`.

Review the whole ZIP before attaching it. Arbitrary paths outside those roots,
escaped or encoded paths, VM and volume labels, other log content, and anything
visible in screenshots can still disclose personal information. Logs opened
directly through **Show VM Files** or a `sheep boot` run directory are the original
files. Review any log or excerpt from those locations and remove personal
information from the copy you share.

- [E-Maculation Setup Guide](https://www.emaculation.com) and
  [Forum](https://www.emaculation.com/forum) — general classic Mac emulation help.
- [Macintosh Garden](https://macintoshgarden.org) and
  [Infinite Mac](https://infinitemac.org) — classic Mac software and quick-start images.
- [68k MLA Community](https://68kmla.org) — classic Mac hardware/software community.
- [SheepStation issues on GitHub](https://github.com/khawkins98/sheepstation/issues) — to report a
  bug or request a feature.
