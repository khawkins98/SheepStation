# SheepStation User Handbook

For people running Mac OS 9.2.2 with SheepStation on an Apple Silicon Mac who want to know how a
setting behaves, or who launch the SheepShaver engine from the command line. **Prefer a GUI?**
[SheepStation](../../SheepStation/README.md) provides first-run setup, VM library, settings, and
**Inspector**; this handbook covers CLI, prefs, and runtime behavior.

**Mac OS 9.2.2** is the recommended product setup (thin emulation, execution optimizations, ATI
graphics). Other Classic Mac OS releases are
[softly deprecated and less tested](../../docs/newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy):
they have worked in testing, but your mileage may vary; the
[legacy setup](#legacy-standalone-oldworld-setup-softly-deprecated) stays available.

**Using SheepStation**

- [Recommended Mac OS 9.2.2 setup](#recommended-mac-os-922-setup)
- [Shutdown and Restart](#shutdown-and-restart), including
  [starting several Macs at once](#starting-several-macs-at-once)
- [Display, resolution and input](#display-resolution-and-input)
- [PRAM and NVRAM settings](#pram-and-nvram-settings)
- [Networking](#networking): [internet](#connect-mac-os-922-to-the-internet),
  [secure websites (SheepSSL)](#secure-websites-sheepssl), [VDE](#vde-virtual-distributed-ethernet)
- [Guest Tools & Setup Wizard](#guest-tools--setup-wizard)
- [Automation (MCP)](#automation-mcp)
- [Troubleshooting](#troubleshooting), including
  [bug reports and personal information](#bug-reports-and-personal-information)

**Reference**

- [Prefs Reference](#prefs-reference) (syntax, keys, [environment variables](#environment-variables))
- [System architecture](#system-architecture), including [New Classic](#new-classic-experimental)
- [Legacy standalone OldWorld setup (softly deprecated)](#legacy-standalone-oldworld-setup-softly-deprecated)
- [Building, testing and engine internals](#building-testing-and-engine-internals): where the
  developer material lives

## Recommended Mac OS 9.2.2 setup

Use [SheepStation's setup guide](../../SheepStation/README.md#create-your-first-vm) for universal
Mac OS 9.2.2 installation or a supported installed ATA disk. Boot media supplies its exact
`v02.28` ROM automatically, and **SheepStation Display** is the default display for new Macs (with
accelerated 2D QuickDraw, Follow Window Size on, and optional Hosted OpenGL Preview via Guest Tools). Virtual Memory follows Mac
OS's Memory control panel at 128, 256, 512, and 768 MB (fresh/unconfigured 9.2.2 disks default to VM
on) and stays off at 64 MB and 1024 MB (matching real 1 GB Power Macs); override per Mac in **Mac
Settings → Mac Memory** (**Follow Mac OS**, **On**, or **Off**; VM costs ~11% more host CPU work).
Optional **UnClassic** Linux apps require at least 128 MB of RAM, Coherent Memory, and the automatic
`v02.28` ROM ([SheepStation UnClassic guide](../../SheepStation/README.md#unclassic-debian-13-linux-apps)). Standalone launches use the same default: set
`NS_M18_GUEST_VM_OFF=1` to keep VM off (logged on `[VM-STATE] policy=`). For standalone setup, see
[Getting Started](../../docs/GETTING-STARTED.md#configure-and-build) and the [launcher guide](../tools/README.md);
bare `sheep boot` boots the universal 9.2.2 installer read-only with its own ROM.

## Shutdown and Restart

- **Special > Shut Down:** Cleanly exits, runs cleanup, and prints JIT coverage/missed-opcode summary.
- **Special > Restart:** On NewWorld profiles, resets in-process in the same PID
  (`ns_newworld_reset_machine()`, `[RESTART-POLICY] mode=same-pid source=default`), keeping process,
  running Mac window, and native NVRAM wire intact (exits 70 if durability/runtime reopen fails).
  The legacy exit-75 relaunch loop and `NS_NEWWORLD_RESTART` are retired. OldWorld and New Classic
  stop cleanly on Restart.
- **Closing the window:** Triggers a clean exit.
- **Force quit:** Verify the exact owned PID (`emu_pid` in slot lease, or executable/args/image for
  direct runs) and send `SIGTERM` first; escalate that same PID only if needed. Never kill by
  process name.

### Software Update and Shut Down

Mac OS 9.2.2 enables a weekly Software Update check on first boot whose background run can dismiss
the Shut Down dialog without shutting down. SheepStation clears that weekly day
in Mac OS's `Software Update Preferences` on first stopped shutdown after install (recording the
original in `software-update-schedule.json`; re-enable in guest **Control Panels > Software
Update**). Pre-existing/imported stopped 9.2.2 Macs prompt on startup (**Turn Off**, **Not Now**,
or **Don't Ask Again**).

### Starting several Macs at once

SheepStation runs up to 3 Macs concurrently. Starting another (or during a solo dev test) shows
**Waiting for another Mac to shut down…** (or **Waiting for a test run on this computer…**) with
**Cancel Start** and remaining time, waiting up to ~1 minute before reporting **did not start**.
After an unexpected quit, a full slot pool shows **Clearing up after a Mac that quit
unexpectedly…** and may wait up to a minute (or need **Retry Start**); slots held by another host
login require restarting the computer. Launcher failures quote the last launcher line. CLI
`sheep boot` keeps a 2-hour `NS_HOST_WAIT` default; only the app caps waits at 1 minute.

<a id="changing-the-guest-resolution"></a>

## Display, resolution and input

`screen` sets boot resolution. A size chosen in the **Monitors** control panel is saved by Mac OS and
used at the next start instead. `video_mode_list full` advertises every host-fitting catalogue mode
(`640x480–1600x1200`) for live switching in **Monitors** without restarting; `legacy` caps the list
below startup size (`NS_VIDEO_MODE_LIST=legacy|full` overrides, invalid values fall back to legacy).
Startup logs offered modes as `[VIDEO] advertising 7 resolution(s), boot=800x600 host=2560x1600: ...`.

- **Display adapters (NewWorld):** New managed 9.2.2 VMs default to **SheepStation Display**
  (native framebuffer with accelerated 2D QuickDraw enabled by default, desktop and widescreen
  modes, custom startup sizes within host limits, **Follow Window Size** on by default, and optional
  **Hosted OpenGL Preview** via Guest Tools 17 or later or the standalone `Hosted OpenGL Setup.iso` disc).
  Stock NDRV 2D acceleration handles 16-bit and 32-bit opaque rectangle fills and `srcCopy` blits (`>= 64 px`)
  with zero Guest Tools installed; 8-bit depths, masked or blended transfer modes, and complex
  non-rectangular clips fall back transparently to stock Color QuickDraw. **Hosted OpenGL Preview**
  accelerates OpenGL 1.1 / AGL applications (such as Quake III Arena, GLTron, and CINEBENCH) on
  SDL3 GPU/Metal via an opt-in Guest Tools library exchange and pauses saved-session snapshots while
  enabled (because host GPU contexts are process-local). Existing Macs keep their saved adapter;
  the pre-start graphics chooser modal is retired. Under `Deprecated` in **Mac Settings → Display**,
  three manual options remain: **Standard Display** (unaccelerated 2D compatibility option with
  desktop/widescreen and custom sizes), **ATI Rage 128 Pro** (`1002:5046 / ATY,Rage128Ps`; sole ATI
  3D option, rendering still in development; used by direct **RAVE**-only titles such as
  RAVE-renderer Deus Ex and software requiring emulated ATI hardware drivers; follows host window
  changes using valid native modes on 9.2.2/v02.28), and experimental **ATI Radeon R100 / 7200-class**
  (needs extracted `ATY,Rage6ag`, fixed at `640x480`, with repaint, driver-wait, and unaccepted-3D
  limits).
- **Follow Window Size (`dynamic_resize`):** Enabled by default on new managed SheepStation Display Macs
  (existing prefs kept; set `dynamic_resize false` or `NS_DYNAMIC_RESIZE=0` for fixed resolution +
  scaling/letterboxing; fullscreen and chroma-key overlays stay fixed). After a running Mac window
  drag settles for `NS_DYNAMIC_RESIZE_SETTLE_MS` (350 ms), SheepStation previews current/selected
  size, depth, and scaled rectangles and asks before switching (**Keep Current Resolution**,
  **Change Resolution**, or **Choose another size** from the validated driver catalogue; failed
  queries are not reported as empty; stale proposals and no-op current-size selections do not
  switch; nearest-fit resizes the window to the new framebuffer while manual picks fit inside the
  current window). Startup defers to the latest size until Finder settles; switches can pause
  several seconds (classic gray desktop; safety wait requires 300 advancing guest Ticks + qualified
  End IRQ). Larger ATI modes may drop colour depth (retained until changed in Monitors). Standalone
  native window following remains automatic when enabled. **Available Resolutions** configures
  SheepStation Display and Standard Display independently of Follow.
- **Input capture & edge release:** With the software cursor, one click inside a released guest
  window captures relative input (click is not forwarded); focus loss or `Ctrl-F5` (default hotkey)
  releases. Hardware-cursor input remains absolute. Pushing off any screen edge releases
  without a hotkey (`[input] edge release: ...`): pauses for `mouseedgedwell`, ignores stops at a
  menu bar or held mouse buttons, and requires sustained push (`mouseedgepush`; corner axes do not
  sum — simultaneous diagonal crossings pick horizontal deterministically). Tune via prefs or
  `edge_release 0|1` in `runtime_control`, or disable with `mouseedgerelease false`. Without a guest
  cursor feed, falls back to integrated host deltas (`position source=integrated`), which can lead
  during fast clamped movement (`Ctrl-F5` stays exact). `mousegrabscale` (**Mac Settings → Mouse &
  Keyboard → Captured Mouse Speed**) is a linear multiplier; `SDL_MOUSE_RELATIVE_SPEED_SCALE` is
  an advanced override.

<a id="window-settings-dialog-and-capture"></a>

> **Window, settings dialog and capture are three separate controls.** `nogui true` only
> skips the settings dialog, never making a run headless. The native SDL guest window hides when
> `NS_SDL_HIDE_WINDOW=1` is set (window only; e2e lanes set it via `NS_E2E_HIDE_WINDOW=1`) or when
> `NS_SILICONSHEEP_CONSOLE` is set.
> `NS_SILICONSHEEP_SHOW_SDL=1` shows it anyway. Capture guest pixels via the native console
> (`CONSOLE_FRAME` SHM / `RpcConsole.capture()` or SheepStation screenshots; engine-side VNC has
> been removed): native macOS window captures of
> the SDL window can fail (`could not create image from window`) while visible. `[WINDOW] intent`
> and `[WINDOW] created` log requested vs SDL flags, not on-screen presence.

## PRAM and NVRAM settings

<!-- Maintainer note: labels and behaviour below follow SheepStation as merged (#2759, #2769,
     #2773: src/shared/native-nvram-choice.ts and the backend messages in main.rs/vm.rs).
     Re-check them if those strings change. Technical detail: docs/newworld-boot/NVRAM.md.
     The switch-on of older Macs is core/src/vm/native_nvram_start.rs. -->

Every Mac OS 9.2.2 Mac that can have its own PRAM keeps these settings by default. You can turn
this off, turn it on again or reset it for each Mac.

### What PRAM is

Classic Mac OS stores early-startup settings in **PRAM** (on 9.2.2-era Macs, flash **NVRAM**; used
interchangeably here): highlight colour, startup disk, sound and time zone. Only highlight
colour is tested end-to-end; other PRAM settings should behave the same but are untested. Current
date/time always comes from the host on start.

### What you get

- **Per-Mac storage:** kept with each Mac's bundle; starts from Mac OS factory defaults (e.g.,
  lavender highlight colour — SheepStation sets nothing).
- **Persistence:** changes (such as Appearance highlight colour) survive **Special > Restart** and
  **Special > Shut Down** + relaunch. Crashes or Force Stop can lose only the latest unsaved change.

### Which Macs can use it

- **New Macs:** **Remember PRAM settings (recommended)** on **Mac Name** is ticked. If you untick
  it, SheepStation remembers that you chose **Off**.
- **Macs from before this was the default:** if you never chose **Off**, SheepStation turns it on
  the next time the Mac starts, and says so once in the Library window. Nothing on the disk changes.
  Mac OS starts from its factory PRAM settings, so you may need to set the time zone and similar
  settings again once. Until that start, **Mac Settings → PRAM** shows **On** and says "from the next
  start". If SheepStation cannot turn it on, for example because less than 16 MB of disk space is
  free, the Mac starts as before, a message says why, and the next start tries again.
- **A suspended Mac** first resumes as it was. It gets its own PRAM at the first start after a
  shutdown.
- **A Mac that runs in New Classic** gets it at its first start in Coherent Memory. New Classic does
  not use it.
- **Setting up OS 9.3** turns it on first if you never chose **Off**, because the 9.3 installer
  needs it. If that fails, the Mac stays as it was and a message says why.
- **Spare Macs** get it when they are made, if the original Mac has it or would get it at its next
  start. A Spare Mac made earlier, or from a New Classic Mac without it, stays **Off** until you
  turn it on.
- **Macs that cannot have it:** **Unavailable for this Mac** (greyed out, with the reason) if the
  Mac does not run 9.2.2, lacks its own system disk, or uses a custom ROM rather than its
  installer/disk ROM.

### Turning it on or off

1. Shut down the Mac (**Shut down to change** shows while running).
2. Open **Mac Settings → PRAM**, set **Remember PRAM settings** to **On (recommended)** or **Off**,
   and confirm.

- **Off** stays off until you turn it on again. While it is off:
  - Mac OS forgets its PRAM settings at every restart and starts with standard ones (for example a
    black highlight colour and no time zone).
  - The menu bar clock can show 12:00 AM while the Mac sleeps. It is right again after waking.
  - SheepStation OS 9.3 cannot be installed, because its installer has to restart from the hard disk.
  - Saved PRAM settings are kept, not deleted. A suspended state or snapshot that was saved while it
    was on cannot be opened until you turn it on again.
- **On again:** resumes previously saved PRAM.
- **On for the first time:** starts with fresh factory PRAM (nothing from when it was off carries
  over).

### Duplicating a Mac

**Duplicate** copies disks and settings, not PRAM (*"Settings that Mac OS keeps in PRAM, such as
sound volume and time zone, start fresh in the copy."*): the copy keeps the **Remember PRAM
settings** toggle state (also an **Off**), starts with fresh factory PRAM if on, and retains on-disk
Preferences.

### Restoring a disk

Restoring from a backup leaves PRAM unchanged (*"Restoring the disk doesn't change this Mac's PRAM
settings."*), matching real-Mac separation between machine PRAM and disk.

### Suspended states and snapshots from before

A suspended state or snapshot holds the whole running Mac, with or without its own PRAM. One that was
saved before this Mac had its own PRAM still opens: that session runs without it, as it did when it
was saved, and so do snapshots you take in it. The Mac's saved PRAM is not touched meanwhile, and the
next normal start uses it again.

### If a Mac won't start because of its PRAM

If **this Mac's PRAM can't be used** (not created completely, missing, damaged, or from another Mac),
SheepStation stops rather than silently resetting. Shut down, open **Mac Settings → PRAM**, and
either turn **Remember PRAM settings** off (preserves file) or choose **Reset PRAM...** (archives
and starts fresh). Minor corruption self-heals silently via Mac OS's dual-copy PRAM.

### Not everything lives in PRAM

Mac OS also stores preferences in System Folder **Preferences files** (e.g., highlight colour lives
in both PRAM and `Mac OS Preferences`), so resetting PRAM may not revert highlight colour, whereas
turning **Remember PRAM settings** off always yields black.

### Setting your time zone

If Setup Assistant was skipped, set your time zone in **Apple menu → Control Panels → Date & Time
→ Set Time Zone...** (persists across restarts when PRAM is on; forgotten on restart when off), or
use **Set Time Zone** from the [Guest Tools disc](#guest-tools--setup-wizard) to match your host
computer's time zone and Daylight Saving Time automatically.
Until set, Date & Time notes **"The time zone has not been specified."** and startup may flash
**"The Date & Time Preferences file is damaged."** — the file is fine; setting the time zone clears
it without deleting anything.

### Resetting ("zapping") PRAM

Command-Option-P-R at startup is unsupported; use **Mac Settings → PRAM → Reset PRAM...** instead
(shut down first; shown once **Remember PRAM settings** has been on, and confirm **Reset This Mac's
PRAM?**). Fresh factory PRAM initializes on next start with Remember PRAM on; old settings are
archived (not deleted); disks and the Remember toggle stay unchanged (though `Mac OS Preferences`
may reapply highlight colour); and reset also repairs damaged/foreign PRAM.

If a reset is interrupted, the Mac refuses to start until you re-run **Reset PRAM...**; if
unrecognized files prevent completion, it refuses rather than deleting anything (keep the folder and
report the bug).

## Moving files into a running Mac

Every route below keeps a file's resource fork and Finder type/creator. The resource fork is
where a classic application keeps its code; a document whose type/creator is set opens in the
program that made it.

- **Drop it on the Mac's window.** Disc images SheepStation can read and Mac archives (`.sit`,
  `.sitx`, `.hqx`, `.bin`, …) are inserted as discs; an image it cannot read (for example an old
  DiskCopy `.img`) is refused with the reason. Other files go onto the Work Disk, or another
  writable disk, when this Mac has one (drop the files inside a folder, not the folder itself).
  Without a writable disk the Mac takes **one item per drop**: the first file or folder arrives as
  a read-only disc holding it, and SheepStation tells you how many others were not added. A drop
  that also contains a disc image or archive inserts that disc and no ordinary file, because the
  Mac has one drive. Drag the item to your hard disk to keep it.
- **Work Disk.** Files dropped on a Work Disk appear on it within a few seconds; Mac OS briefly
  unmounts and remounts the disk while they are copied.
- **Shared Folder.** Connect a folder in **Mac Settings → Shared Folders** while the Mac is stopped.
  It appears as the `Unix` disk, and anything you copy into that folder on your computer shows up
  there straight away, with no restart.

## Networking

### Connect Mac OS 9.2.2 to the internet

On a new Coherent Mac OS 9.2.2 Mac, start the guest and open a familiar HTTP page by name.
The launcher defaults to **Apple GMAC** and **Internet (NAT)**. With the guest set to DHCP,
it gets its IP address, router and DNS server automatically. You can leave all three fields alone.

If you imported a disk, previously disconnected the Mac, or used a manual network configuration:

1. Shut down the guest. In the SheepStation launcher, open **Mac Settings → Networking** for that Mac
   and choose **Internet (NAT)** under **Networking**.
2. Start the guest. In Mac OS 9, open **Apple menu → Control Panels → TCP/IP**. Set **Connect via**
   to **Ethernet** and **Configure** to **Using DHCP Server**. Close the control panel and save if asked.
3. Open an HTTP page by hostname in the guest browser. This checks both the connection and DNS.
   A typical NAT lease shows IP address `10.0.2.15`, router `10.0.2.2`, and name server `10.0.2.3`.
   An address beginning with `169.254` means the Mac assigned its own address. Recheck the two
   menus above if you see that after trying the connection.

**Optional host-call Ethernet adapter.** On a stopped Coherent Mac OS 9.2.2 Mac with separate storage
and automatic ROM v02.28, open **Mac Settings → Networking → Ethernet adapter** and choose
**SheepStation host-call Ethernet (experimental)**. Keep **Internet (NAT)** for outbound internet.
The adapter choice is saved per Mac. Both adapters use the same guest DHCP settings, and you can
switch back to **Apple GMAC (default)** at shutdown. IE5 on the host-call adapter has loaded an
HTTP page by hostname with the existing guest settings.

NAT accepts outbound connections. For inbound connections or AppleTalk between Macs, use
[VDE Bridge](#vde-virtual-distributed-ethernet) and configure the guest for that network.

**Standalone launches.** The supported `sheep boot` profile enables GMAC and uses `ether slirp`
for NAT. For a direct launch, select the backend in prefs. Research profiles and direct
`./SheepShaver` launches keep GMAC off unless `NS_NW_GMAC=1`. To remove the card from the
supported installer profile, use
`sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_NW_GMAC=0`.

### Secure websites (SheepSSL)

<!-- Maintainer note: behaviour below matches origin/main (#3725, #3754, #3755, #3757, #3758,
     #3760, #3771, #3774, #3775, #3782) and docs/dev/SHEEPSSL-BRIDGE-SPIKE.md. Release builds ship
     --with-sheepssl with SHEEPSSL_PRODUCT_DEFAULT_ON=1. -->

Netscape Navigator 4.77 and Internet Explorer 5, the usual browsers on Mac OS 9.2.2, only speak
SSL 3.0. No modern website accepts that, so on their own they can't open `https://` pages.
SheepSSL fixes this from outside the Mac. When a browser in the Mac connects to a secure site,
SheepStation answers its old-style handshake itself, opens its own modern connection to the real
site, and has macOS check that site's certificate with its own trust settings. Then it passes the
page back. You type the site's normal `https://` address; there's no proxy to set up.

The old SSL 3.0 connection never leaves your computer. Only the modern connection goes out to
the internet.

**When it is on.** The per-Mac setting in **Mac Settings → Networking → SheepSSL secure web
(experimental)** has three choices: **Automatic (default)**, **On**, and **Off**. **Automatic**
follows SheepStation's built-in default (`SHEEPSSL_PRODUCT_DEFAULT_ON`, which is **on** by default
in release builds), so SheepSSL is on
for both new and existing Macs unless you chose **Off**. SheepSSL only works with **Internet
(NAT)** networking; with **None** or **VDE Bridge**, it is off. Change the setting with the Mac
shut down; it takes effect the next time the Mac starts. If the setting is greyed out, the line
under it says why: the Mac isn't using Internet (NAT), or the SheepShaver engine in use was built
without `--with-sheepssl` (release builds include it). A saved **On** or **Off** choice is kept
while the setting is greyed out.

Plain `http://` pages work exactly as before, with or without SheepSSL.

#### Install the SheepStation certificate once in each browser

Each browser has to trust SheepStation before it will accept the secure pages SheepStation
hands it. You do this once per browser, inside the Mac. SheepStation makes this certificate on
your computer the first time SheepSSL starts, and every Mac on the same computer uses the same
one. If you use both Navigator and Internet Explorer, install it in both.

**From the Guest Tools disc (recommended in SheepStation):**

See [Guest Tools & Setup Wizard](#guest-tools--setup-wizard) for the full disc and wizard guide;
to install just the certificate:

1. Start the Mac with SheepSSL **On** and an empty CD/DVD drive. (You can still insert Guest Tools
   when SheepSSL is off — SheepStation notes *"SheepSSL is off for this Mac, so the certificate is
   not used yet."* — and install the certificate, though `https://` sites won't use SheepSSL until
   it is turned on.)
2. Choose **Insert Guest Tools** in the Console's **Optical Drive** menu or **Mac Settings →
   CD/DVD**. It only inserts while the Mac is running and the drive is empty (it never ejects a
   disc and is never attached at startup).
3. On the Mac OS desktop, run **Setup Guest Tools** (or open **SheepStation Guest Tools** →
   **Secure Web Certificate** and double-click **Install Certificate**). If both browsers are
   installed, **Install Certificate** defaults to a guided **Both** flow (Netscape Navigator
   first, then pausing for you to finish Netscape's wizard before opening Internet Explorer 5),
   or lets you **Choose One...**. The folder also holds **Install in Netscape**, **Install in
   Internet Explorer**, `SheepStation CA.crt`, `Fingerprints`, and `Read Me`.

**From the built-in web page (fallback or standalone SheepShaver):**

If you don't insert Guest Tools (or are running standalone SheepShaver with `sheepssl on` /
`NS_SHEEPSSL=1`), open this address in the browser inside the Mac:

```
http://10.0.2.2:4430/
```

That guided page, **Install the SheepStation certificate**, puts your browser's steps first and
links to `http://10.0.2.2:4430/sheepssl-ca.crt`, which launches the same browser dialogs.

**Browser dialogs (same for both routes):**

- **Netscape Navigator:** a **New Certificate Authority** window opens. Click **Next** three times
  (on the third screen it shows *Certificate for: SheepStation*). Tick *Accept this Certificate
  Authority for Certifying network sites* and click **Next**. Leave *Warn me* unticked, click
  **Next**, type a name such as `SheepStation`, and click **Finish**. The first time you open a
  secure page, Navigator says *You have requested a secure document*; click **OK** or **Don't
  Show Again**.
- **Internet Explorer 5:** it says *You have been sent a Certificate Authority*. Click **View
  Certificate Authority**, tick *I have verified that the Certificate is not a forgery* and *I
  trust the Issuer to verify Internet security*, then click **Accept**. Internet Explorer then asks
  for a **certificate password** three times: to define it, to confirm it, and to add the
  certificate. You can leave it empty and click **OK** each time. Click **OK** when it says the
  certificate authority was added successfully.

From then on, Internet Explorer asks for that certificate password the first time it opens a
secure page after each launch. If you left it empty, click **OK**. This is how Internet Explorer
protects its certificate store, and SheepStation can't turn it off. Internet Explorer may also
say *You are entering a page which is secure*; click **OK**.

To check that it worked, open `https://example.com/`. The page should load with a closed padlock
and no warning.

**Removing the certificate.** In Navigator, click **Security** in the toolbar, then **Signers**
under Certificates, select the name you typed and click **Delete**. In Internet Explorer, choose
**Edit → Preferences**, then **Security** under Web Browser, select *SheepStation Local CA* and
click **Delete**.
<!-- Note: deleting the certificate is UNMEASURED live in both browsers (#3755); steps above are
     unexercised against Navigator 4.77 / IE5 delete controls. -->

The certificate and its keys live on your computer in
`~/Library/Application Support/SheepStation/sheepssl/`. Don't share that folder. If you delete it,
SheepStation makes a new certificate the next time SheepSSL starts, and every browser needs the
install again.

#### When a site's certificate is bad

If macOS doesn't trust a site (for example its certificate has expired, or names a different
site), the browser doesn't get the site. It gets a SheepStation page instead, titled **This site could not
be verified**, naming the site and the reason (for example `trust:expired`). There's no button to
continue anyway, because the browser only ever sees SheepStation's certificate; a warning you
could click past would skip the check that macOS just made. The check happens before the browser's
request is sent, so the page says **No request was sent to the site**: nothing you typed or
submitted reached it.

A page titled **This site could not be reached** means SheepStation couldn't open a connection to
the site at all (`io:` reasons) or refused the destination name (`bad-host`, `io:bad-host`, or
`no-host`), which is a network or hostname refusal, not a certificate verdict. Again, no request
was sent. SheepStation retries transient `io:` connection failures at most twice (up to three
attempts total) before showing it, and never retries trust failures, timeouts, cancellations, or
`bad-host` / `io:bad-host` refusals (`#3782`).

Navigator 4.77 sometimes shows this page in place of the whole page when only one part of it,
such as a style sheet, failed.

#### Limits

- **Only 2001-era browsers are bridged.** SheepSSL answers browsers that offer SSL 3.0, TLS 1.0
  or TLS 1.1 without naming the site in the handshake (SNI), which is what Navigator 4.77 and IE5
  do. Navigator 4.77 and IE5 on Mac OS 9.2.2 are the only browsers tested. Apps that already speak
  modern TLS and keep their own certificates, such as Classilla, are passed straight to the site
  untouched, as if SheepSSL were off.
  <!-- Note: modern-TLS passthrough is host/unit-verified only, not exercised live with Classilla. -->
- **Hostnames containing underscores (`_`) are refused (`#3775`).** Per strict DNS/SNI hostname
  validation (`bad-host` / `io:bad-host`, no retry), hostnames must use only standard DNS
  hostname characters (ASCII letters, digits, hyphens, and dots). Sites or subdomains whose
  hostname contains an underscore (`_`) — as well as IPv6 bracketed literals or
  control/percent/userinfo characters — are refused immediately with the **This site could not be
  reached** error page and fail closed rather than falling back to DNS guessing or bypassing
  verification.
- **Secure web pages on port 443 only (including LAN devices).** Secure mail (IMAP, POP or SMTP
  over TLS), news and other ports are not bridged. When SheepSSL is on, it intercepts **all**
  non-alias port-443 destinations, including local network (RFC 1918 / link-local) addresses such
  as `192.168.1.1:443`. A router, NAS, or LAN device using a self-signed certificate will be refused
  with **This site could not be verified** unless you add its certificate to the macOS Keychain or
  turn SheepSSL off for that Mac.
- **Host loopback access on `10.0.2.x`.** Under **Internet (NAT)** (`ether slirp`), `10.0.2.x`
  addresses are never TLS-intercepted by SheepSSL; every `10.0.2.x` address other than `10.0.2.3`
  (DNS), `10.0.2.2:4430` (the SheepSSL CA page when SheepSSL is on), and `10.0.2.2:515` (the PDF
  printer when enabled) forwards directly to your Mac's loopback (`127.0.0.1`). Any service
  listening on `127.0.0.1` on the host Mac is reachable from the guest. (Policy and exposure
  review informed by Benjamin Herrenschmidt, Snow `85608d80e9` and `40068aa037`, design reference
  only.)
- **The padlock describes the connection to SheepStation, not to the site.** The browser's
  padlock and certificate details show the SheepStation certificate, not the site's real one.
  macOS checked the real certificate before the page reached you, and refused it if it was bad;
  the browser can't show you which certificate that was. SheepStation's own error page also
  shows a closed padlock, so read the page rather than the padlock.
- **Old browsers can't render much of the modern web (CSS compatibility `#3774`).** SheepSSL gets
  the page to the browser, but many current sites rely on scripts, layouts, and HTTP features
  these browsers don't understand, so pages may look broken, unstyled, blank, or very slow.
  Navigator 4.77 also quits on stylesheets containing raw non-ASCII bytes in `0x80`–`0x9F`
  followed by substantial CSS (`#3756`); by default SheepSSL rewrites non-ASCII characters in
  bridged HTTPS `text/css` responses (identity-encoded, up to 2 MiB, UTF-8 or windows-1252) as
  6-digit CSS escapes and strips `Accept-Encoding` on `.css` requests (`#3774`, disable with
  `NS_SHEEPSSL_CSS_ESCAPE=0`). Sheets over 2 MiB, compressed responses on non-`.css` paths, other
  character sets, plain HTTP sheets, and Navigator's own unrelated memory/layout limits remain
  unchanged and can still render poorly or quit.
- **Site names come from the Mac's own lookups.** These browsers don't say which site they want
  until after the handshake, so SheepStation names its certificate after the names the Mac
  recently looked up for that address (UDP DNS only; DNS over TCP is not observed). When several
  sites share one address, the certificate lists all of them. Each request is then sent to the
  site named in the request, and macOS checks that site. If a single connection switches to a
  different site, SheepStation closes it and the browser opens a new one, so each site gets its own
  check. A request that doesn't name its site is answered only when exactly one name is known for
  the address; otherwise you get the "could not be reached" page.
- **Not with VDE Bridge or None.** SheepSSL lives in the Internet (NAT) networking.

#### Simplified pages

<!-- Sources: #47 (decisions comment 2026-12-11: Simplified on by default, banner, HTTPS first),
     SheepShaver/src/sheepssl/sheepssl_simplify.h and sheepssl_html.h. -->

Most modern pages are built for browsers from the last few years: they depend on scripts, newer
layout tags, image formats and text encodings that Navigator 4.77 and Internet Explorer 5 don't
understand. While SheepSSL is on, SheepStation **simplifies** secure (`https://`) web pages on
their way to the Mac, so they can show something readable:

- scripts are removed;
- SheepStation keeps common styles such as fonts, colours and borders and drops newer
  layout rules such as flex and grid. Columns may stack and spacing may change.
- newer layout tags become plain ones, and each image is given a version the browser can load
  where the page offers one; pictures in the newer WebP and AVIF formats are converted to JPEG
  (or PNG where they have see-through parts) and shrunk to at most 800 pixels wide. Only drawings
  in SVG format, and pictures too large to convert, show their description instead;
- text becomes plain characters the Mac can display: most Western European accented letters keep
  their accents, typographic quotes and dashes become plain ones, characters the Mac has no glyph
  for are spelled out (`½` becomes `1/2`, `²` becomes `^2`, `×` becomes `x`, `ý` becomes `y`),
  letters from other European alphabets lose their accents (`ł` becomes `l`), and anything else,
  such as emoji or Japanese, becomes `[?]`.

Each simplified page starts with a grey line: **Simplified by SheepStation · View original**.
Click **View original** to load that one page exactly as the site sent it (the next page you open
is simplified again). Separately loaded stylesheets still follow the Mac’s setting.

It's on by default. To turn it off for a Mac, shut it down, open **Mac Settings → Networking**,
and set **Simplify modern web pages** (just under SheepSSL) to **Off**; it takes effect the next
time the Mac starts. **Automatic** follows SheepStation's default, which is on. The setting is
greyed out while SheepSSL is off for that Mac, since only pages that pass through SheepSSL are
simplified.

Good to know:

- **It's best effort.** Pages are rewritten, not rendered: a page whose content is built entirely
  by scripts can still come out empty, and some layouts still look odd. Big pages (over 4 MiB),
  compressed responses and pages in character sets other than UTF-8 and Windows Latin-1 are
  passed through unchanged.
- **It's not a safety filter.** Any site can link to its own **View original** address, and the
  rewrite can miss things, so don't rely on it to remove scripts or anything else for protection.
- **Only secure pages.** Plain `http://` pages are not simplified.
- **Pages cached while it was off can show the original** until the browser fetches them again.
  Reload the page; if the original still shows (the site may tell the browser its copy is
  current), empty the browser's cache in its preferences. Simplified copies are marked to be
  fetched again, so switching simplification off normally shows the original on the next load;
  pages reached with Back or Forward may still come from the browser's history.

Advanced users launching SheepShaver directly can set `sheepssl_simplify off` (or `on`, `auto`)
in the prefs file, or `NS_SHEEPSSL_SIMPLIFY=0`/`1`/`auto` in the environment for one run; the app
ignores an inherited `NS_SHEEPSSL_SIMPLIFY` and uses the Mac's setting. `boot.log` says which
won, for example `[SHEEPSSL] html_simplify=on source=default` or
`[SHEEPSSL] html_simplify=off source=pref`.

#### Privacy

SheepStation decrypts each page in order to check the real site and pass the page on; that's how
the bridge works. It doesn't write page contents or headers to its logs. By default `boot.log`
records only each secure request's method, site name, and the **first** path segment (for example
`GET example.com /account/...`, truncated at 16 bytes or at `;`/`=`/`%2F`, with `/` for the
root) — no query string, query length, or hash is logged. Setting `NS_SHEEPSSL_LOG_URLS=1` logs
full request lines (including queries) and the CA page's User-Agent, for local debugging only;
don't post such a log.

#### Turning it off

In the app: shut the Mac down, open **Mac Settings → Networking**, and set **SheepSSL secure web
(experimental)** to **Off**. The Mac then behaves as if SheepSSL didn't exist: port 443 connects
straight to the site, and Navigator and IE5 can't open modern `https://` sites.

Advanced users launching SheepShaver directly can set `sheepssl off` (or `sheepssl false`) in
the prefs file, or `NS_SHEEPSSL=0` (or `off`) in the environment, which overrides the pref for
that run (`sheepssl auto` and `NS_SHEEPSSL=auto` follow `SHEEPSSL_PRODUCT_DEFAULT_ON`, which is on).
The app ignores an inherited `NS_SHEEPSSL` and uses the Mac's setting. `boot.log` prints one line
saying which one won, for example `[SHEEPSSL] state=off reason=pref-off` or
`[SHEEPSSL] state=on reason=default(auto)`. Developer detail is in
[DIAGNOSTICS.md](DIAGNOSTICS.md#sheepssl-https-bridge-sheepssl-ns_sheepssl-3725).

#### Troubleshooting SheepSSL

- **Navigator says "no common encryption algorithm(s)", or IE5 can't open any `https://` site:**
  SheepSSL isn't running for this Mac. Check that **Mac Settings → Networking → SheepSSL secure web
  (experimental)** is **Automatic (default)** or **On** (not **Off**), networking is **Internet
  (NAT)**, and you restarted the Mac after changing it. In `boot.log`, the `[SHEEPSSL] state=` line
  says why it's off.
- **The browser questions the certificate on every secure site:** the SheepStation certificate
  isn't installed in that browser yet (for example Navigator shows *New Site Certificate*), or the
  certificate folder was deleted and a new one made. Install it again as above.
  <!-- Note: exact missing-CA prompt wording in IE5 is UNMEASURED; quote once recorded. -->
- **Navigator shows Certificate Name Check, or IE5 says the certificate name is not correct:**
  SheepStation didn't see a recent lookup of that site's name, so the certificate doesn't list
  it. Reload the page or retype the address. macOS still checks the real site either way.
- **Internet Explorer asks for the certificate password:** expected, once per launch. Click
  **OK** if you left it empty.
- **"This site could not be reached":** try again, or check the site's hostname. Some servers drop
  macOS's initial connection and SheepStation retries transient `io:` errors at most twice (up to
  three attempts total); hostnames containing underscores (`_`) or invalid host syntax (`bad-host`
  / `io:bad-host`) fail closed immediately without retrying. If a browser on your computer can't
  open a valid site either, the problem is your network or the site.
- **"This site could not be verified":** macOS doesn't trust that site. SheepSSL won't load it.
- **Pages stall or the browser seems stuck on a secure site:** press Stop and reload. If that
  doesn't help, choose **Special → Restart** in Mac OS; a Restart closes every secure connection
  and makes SheepStation forget the names and sessions it learned.
- **Navigator quits on launch or on a heavy modern page:** Navigator's stock home page loads
  `https://www.apple.com`, whose raw UTF-8 stylesheets previously caused Navigator 4.77 to quit
  (`#3756`). SheepSSL now escapes non-ASCII stylesheet bytes automatically (`#3774`), so `apple.com`
  survives by default, though sheets over 2 MiB, unsupported charsets, `NS_SHEEPSSL_CSS_ESCAPE=0`,
  or Navigator's own layout/memory bugs can still crash it. Open Navigator's **Edit → Preferences →
  Navigator** and set a blank or simpler home page if a heavy page causes trouble.

### VDE (virtual distributed Ethernet)

With `--with-vdeplug` and `vdeplug` (`brew install vde`; `libvdeplug.h`), VDE enables bidirectional
Ethernet, bridging, inbound connections, and TAP devices (`ether vde` for default socket;
`ether vde:<dest>` persists a `vdeplug` URL across runs; changes apply next launch). Local/default
VDE reconnects on classified failures with `250 ms–5 s` backoff and sanitized logs; `cmd://` and
remote URL plugins require an emulator restart after loss. If the build did not find `libvdeplug`,
VDE support is compiled out and `vde`/`vde:` prefs are ignored (`configure` prints
`VDE support ...... : yes` when enabled).

Example — remote TAP over ssh:

```
./SheepShaver --ether 'vde:cmd://ssh root@server vde_plug tap://tap0'
```

- **No SheepStation PDF printer under VDE:** The built-in SheepStation PDF printer (`10.0.2.2:515`)
  only listens on **Internet (NAT)** (`ether slirp`) and requires guest **TCP/IP** configured for
  slirp. Under VDE (`ether vde` / `vde:<dest>`) or Networking Off, the PDF printer is inactive;
  print to a network printer on your bridged LAN or switch to Internet (NAT) to save PDFs.

#### AppleTalk and #GlobalTalk over VDE (`tashrouter`)

SheepStation already speaks standard VDE (`--with-vdeplug`, `ether vde` / `ether vde:<dest>`), so
connecting to an external AppleTalk router or `#GlobalTalk` (LocalTalk-over-UDP) bridge such as
`lampmerchant/tashrouter` (`GPL-3.0`, run as an external host process) needs no custom emulator
protocol:

1. **Start a VDE switch on your Mac** (`brew install vde`):

   ```bash
   vde_switch -s /tmp/vde.ctl --nostdin
   ```

2. **Connect your external router/bridge to the same VDE switch.** Run `tashrouter` (and any
   host TAP / `vde_plug` Ethernet interface it uses for EtherTalk) against `/tmp/vde.ctl` per your
   `tashrouter` zone/UDP configuration.
3. **Point SheepStation at VDE and disable `fastappletalk`.** Because `fastappletalk true`
   shortens `GetMyZone` discovery to a ~300 ms window that can miss external AppleTalk routers,
   keep `fastappletalk false` for bridged AppleTalk:
   - **SheepStation app:** shut down the Mac, open **Mac Settings → Networking**, select **VDE
     Bridge** (`/tmp/vde.ctl` or your switch path), and switch **AppleTalk startup** off fast
     discovery (`fastappletalk false`).
   - **Standalone prefs / CLI:** add to your prefs (or pass `--ether` / `--fastappletalk`):

     ```text
     ether vde:/tmp/vde.ctl
     fastappletalk false
     ```

4. **Configure Mac OS 9.2.2:** boot the guest, open **Apple menu → Control Panels → AppleTalk**,
   set **Connect via** to **Ethernet**, save if prompted, then open **Chooser** to browse zones
   and AppleShare servers.

## Guest Tools & Setup Wizard

**SheepStation Guest Tools** is a virtual CD of optional Mac OS utilities. The wizard lets you
choose which tools to run. Review the checklist before continuing. Finder Hibernate Menu and
QuickTime Webcam install system extensions.

### Setting up after Mac OS installation

In **Finish Installation**, select **Start Guest Tools setup when Finder opens** before you
choose **Eject CD & Start Mac**. SheepStation waits for the installed desktop and an empty drive.
If the wizard does not open, double-click **Setup Guest Tools** on the disc. You can leave
CD AutoPlay off. This option applies to one startup. If you skip it, you can insert the disc later.

### Inserting the Guest Tools disc

1. Start your Mac and wait for the Finder desktop. Ensure the CD/DVD tray is empty (if another
   disc is mounted, eject it in Finder with **Special → Eject** and click **Eject Disc** in
   SheepStation).
2. Choose **Insert Guest Tools** in the Console's **Optical Drive** menu or under **Mac Settings →
   CD/DVD → Guest Tools**. (Unavailable while stopped, while another disc or the **UnClassic**
   volume occupies device 1, or while a removable disk is attached — except when **Finish Installation**
   defers `UnClassic` for that startup; otherwise turn UnClassic off temporarily in **Mac Settings →
   UnClassic**.)
3. The **SheepStation Guest Tools** disc appears on the Mac OS desktop with a top-level `Read Me`,
   **Setup Guest Tools**, a hidden `Guest Tools Index` (`kIsInvisible` in Finder), and one folder per component.

### Guided setup with Setup Guest Tools

Double-click **Setup Guest Tools** at the root of the disc to open a native Mac OS checklist of
setup steps read from `Guest Tools Index`:

- On Guest Tools 10 and later, click a name or press Up and Down to read the description below
  the list. Click the checkbox or press Space to change the selection. **Defaults**
  restores the selections for this launch.
- Choose **Review** to see the launch order. **Back** preserves your choices.
  **Run Tools** starts the selected steps. **Cancel**, Escape or Command-`.`
  exits before launch. Older discs may run the selection directly with **Continue**.
- If SheepSSL has not created `SheepStation CA.crt` yet, **Secure Web Certificate** starts
  unchecked with **Certificate not ready**.
- For **Secure Web Certificate**, **Network Check**, **Desktop Setup**, and **SheepStation
  Settings**, finish the task and choose **Next** in the wizard. For other tools the wizard
  advances when you quit the tool. Guest Tools 11 shows **Installed**, **Removed**, **Canceled** or **Failed**
  when Finder Hibernate Menu or QuickTime Webcam reports a result.
  **Unconfirmed** means setup received no result. Check the tool before trying again.
  The wizard reports the disc version to SheepStation only after a confirmed
  extension installation or update. Removing an extension does not clear a
  previous receipt. Certificate and time zone results are reported separately.
  On older discs, **Ran** means only that the tool opened.
- If a component reports system changes, save open documents and choose **Restart** once at the
  summary, or **Later** (the default) to restart from Finder’s **Special** menu when ready.
  With Guest Tools 11, you can shut down from the Mac Library while reviewing
  choices or viewing results. Finish any running installer first. Shutting down
  leaves pending choices uninstalled.
  SheepStation tries to eject the automatic setup disc on restart. If the checklist reappears,
  choose **Cancel**. Manually inserted Guest Tools discs do not launch the wizard automatically.

### Running components standalone

Every component works on its own without the wizard. Open any component folder on **SheepStation
Guest Tools**, read its `Read Me` first, and double-click its application or open its HTML files
directly.

### Included components

| Component | What it does | Wizard default |
|---|---|---|
| **Direct Pointer** | Installs the `SheepStation Pointer` extension into `System Folder:Extensions` so your host macOS cursor tracks 1-to-1 inside Mac OS 9 at 60 Hz without relative-mouse capture (requires a restart). | Checked (`run`) |
| **Secure Web Certificate** | Installs this host's SheepStation CA certificate in Netscape Navigator 4.77 and/or Internet Explorer 5 via each browser's own certificate dialog (`Install Certificate` defaults to **Both** or **Choose One...**, alongside `Install in Netscape`, `Install in Internet Explorer`, `SheepStation CA.crt`, `Fingerprints`; fallback `http://10.0.2.2:4430/`). See [Secure websites (SheepSSL)](#secure-websites-sheepssl). | Checked (`interactive`; unchecked if CA not ready) |
| **Classic Web Starter** | Provides `Open Start Page` (finder-safe launcher), `Start Page.html`, and `Bookmarks.html` (`SheepStation Classic Web` bookmark folder) in classic HTML for Navigator 4.77 and IE5, linking both plain `http://` classic sites and SheepSSL `https://` sites. | Standalone (open from its folder) |
| **Set Time Zone** | Reads the host-generated `Host Time Zone` file (`SHEEPSTATION-TIMEZONE/1`), compares your Mac's current setting with the host's GMT offset and Daylight Saving Time, and updates `WriteLocation` on confirmation. If the Mac has no saved latitude and longitude, it also stores those of the host time zone's reference city (not your location). A saved position is never replaced. Network Time recognizes the zone only if that city is within about 9 km of one Apple lists: Berlin, Paris and New York are, but Auckland and Adelaide still give a "time zone is not valid" warning. Choosing a city once in **Date & Time** avoids it. | Checked (`run`) |
| **SheepStation Printer** | Installs the `SheepStation PDF` PostScript Printer Description (PPD) into `System Folder:Extensions:Printer Descriptions` (also includes an optional `SheepStation Architectural` large-format PPD in its folder for manual install), creates and selects the `SheepStation PDF` LPR desktop printer (`10.0.2.2`, queue `sheepstation`), and offers **Print Test Page** to verify end-to-end PDF output (and optional forwarding to a macOS CUPS printer via **Print…**). Includes `Read Me` with manual Desktop Printer Utility fallback steps. | Checked (`run`; applies when PDF Printer is on with Internet NAT) |
| **Finder Hibernate Menu** | Installs the optional `SheepStation Hibernate` extension into `System Folder:Extensions`, adding **Special → Hibernate** to the Mac OS 9 Finder to suspend the running Mac to disk (~2 s APFS resume; requires a restart; unavailable while UnClassic is enabled). | Checked (`run`) |
| **QuickTime Webcam** | Installs the optional `SheepStation Webcam` extension (`Setup Webcam`) so QuickTime apps can capture video from an opt-in macOS camera or test pattern enabled in **Mac Settings → Sound** (requires a restart). | Unchecked (`run`) |
| **Network Check** | Queries Open Transport (`OTInetGetInterfaceInfo`) for IP address, subnet mask, router, and DNS server, probes SheepSSL bridge reachability at `http://10.0.2.2:4430/`, and provides an **Open TCP/IP** button to open `System Folder:Control Panels:TCP/IP` directly. | Checked (`interactive`) |
| **Shared Folder Helper** | Checks whether SheepStation's ExtFS `Unix` shared volume is mounted, offers **Open Unix** in Finder or **Make Alias…** to place a `Unix` alias on the Desktop or in `Apple Menu Items` (asking before replacing an existing item), or explains how to configure **Mac Settings → Shared Folders**. | Checked (`run`) |
| **Desktop Setup** | Personalizes your Mac OS 9 Desktop: creates a `Classic Mac Links` Desktop folder of native Internet Location shortcuts (Macintosh Garden, Mac OS 9 Lives, FrogFind, 68k.news, SheepStation, and SheepStation Secure Web), reversibly moves stock Mac OS 9 Desktop aliases (`Register with Apple`, `Browse the Internet`, `Mail`, `QuickTime Player`) into `Unused Desktop Items`, and installs four SheepStation artworks into `System Folder:Appearance:Desktop Pictures:` while setting your chosen wallpaper via Appearance. | Unchecked (`interactive`) |
| **Guest System Report** | Read-only diagnostic tool that writes `SheepStation System Report.txt` (`SimpleText`) on your Desktop after confirmation, recording Mac OS version, machine type, Virtual Memory/RAM, display mode, Open Transport IP/DNS, mounted volumes, and time zone GMT offset/DST. | Unchecked (`run`) |
| **System Preset** | Reversibly disables unused Mac OS 9 services for a single-user Mac (Multiple Users, USB Printer Sharing, and unused iTunes portable device drivers), previewing every file before moving active items to `(Disabled)` folders and recording moved items in `System Folder:Preferences:SheepStation Preset Snapshot`. Credited to Mac OS 9 Lives contributors DieHard and macTron. | Unchecked (`interactive`) |
| **Get Classic Software** | Copies selected classic apps, add-ons, and native Mac OS 9 Appearance Manager themes (`System Folder:Appearance:Theme Files:`) to Mac OS 9. For a 1-click flow without swapping discs, choose **Devices → Optical Drive → Software Library…** in SheepStation: the host downloads and prepares your selections and inserts a single self-contained Classic Software disc containing both this app and the payload (works with SheepSSL off). Advanced users can also stage/prepare on the host (`sheep classic-software stage` / `prepare`) or open a payload folder via **Choose Folder**. | Unchecked (`interactive`) |
| **SheepStation Settings** | Native 3-tab Mac OS 9 control-panel application (**General**, **Hardware**, **Sharing & Network**) with live **Mac Name** editing, live host-parity toggles (host audio mute, display resolution lock, PDF Printer **Open in Preview**), a 4-step Platinum **Mac Memory** slider (`64 / 128 / 256 / 512 MB`, staged for next restart — choose `768` or `1024 MB` in host **Mac Settings → Mac Memory**), live integration status (works with Networking Off, VDE, or Internet NAT), and deep-links to the matching **Mac Settings** section on your Mac. Includes a reversible **Install on Mac…** option that copies the self-contained application into `Control Panels` or `Apple Menu Items` so it keeps working after Guest Tools is ejected. | Unchecked (`interactive`) |
| **SheepStation Dock** | Optional clean-room floating Platinum launcher bar for Finder, Control Panels, Apple Menu items, SheepStation Settings, and Desktop apps. Opt-in only; never modifies `Startup Items` on its own. | Unchecked (`interactive`) |
| **Hosted OpenGL Preview** | Reversibly exchanges `OpenGLLibrary` on Mac OS 9.2.2 (`Standard Display` or `SheepStation Display`, 32-bit color) with SheepRazor 0.2.2 (GPL-2.0-or-later) and backs up Apple's `OpenGLLibrary` (`Install Hosted OpenGL` / `Restore Apple OpenGL`). | Unchecked (`run`; applies when Hosted OpenGL Display is eligible) |
| **SheepStation Agent** | Optional background-only helper installed into `System Folder:Startup Items` by **Setup Agent** for cooperative host-driven `open`, `activate`, `quit`, Finder window inspection, read-only local disk access (`read`), and bounded AppleScript execution (`run_script`). Inert unless the host arms the session (`NS_GUEST_AGENT_ARM=1` and a per-session nonce). Remove by deleting `SheepStation Agent` from `Startup Items` or re-running **Setup Agent**. | Unchecked (`run`) |

### Guest Tools updates

SheepStation remembers which Guest Tools disc version and component versions each Mac has inserted.
When a newer release ships an updated disc or component:

- The menu item reads **Insert Guest Tools (Update Available)** in **Devices → Optical Drive**.
- **Mac Settings → CD/DVD** displays an **Update available:** banner listing the new disc version
  and updated components (and, if an older Guest Tools disc is still in the drive, reminds you to
  eject it first before inserting the new one).

### Ejecting and reversing changes

Guest Tools installs **zero background daemons** and only adds files you opt into during setup (such as **Finder Hibernate Menu**'s optional `SheepStation Hibernate` INIT or **SheepStation Settings** if copied on disk). When you are
done, select **SheepStation Guest Tools** in Finder and choose **Special → Eject** (Command-E),
then click **Eject Disc** in SheepStation. Each component is individually reversible:

- **Secure Web Certificate:** delete the SheepStation CA in Netscape (**Security → Signers →
  Delete**) or Internet Explorer (**Edit → Preferences → Security → Delete**).
- **Classic Web Starter:** reset your Home Page in browser preferences (**Use Default**), and delete
  the **SheepStation Classic Web** folder from Bookmarks or Favorites.
- **Set Time Zone:** open **Apple menu → Control Panels → Date & Time → Set Time Zone…** (or toggle
  Daylight Saving Time) to choose any time zone.
- **Network Check:** read-only; changes nothing on your Mac (any manual **TCP/IP** changes can be
  reverted in that control panel).
- **Shared Folder Helper:** drag any `Unix` alias from your Desktop or `System Folder:Apple Menu
  Items` to the Trash; to disconnect the shared folder itself, clear **Shared Folders** in **Mac
  Settings** while the Mac is stopped.
- **Desktop Setup:** open **Desktop Setup** and click **Restore Tidied** to move stock Desktop
  aliases back out of `Unused Desktop Items`; drag `Classic Mac Links` to the Trash to remove the
  link folder; or switch or clear the Desktop picture in **Apple menu → Control Panels → Appearance
  → Desktop**.
- **Guest System Report:** drag `SheepStation System Report.txt` from your Desktop to the Trash.
- **System Preset:** open **System Preset** and click **Restore Snapshot** to move every recorded
  item still in `(Disabled)` back to its active folder (then restart Mac OS 9), or re-enable any
  item individually in **Apple menu → Control Panels → Extensions Manager**.
- **SheepStation Settings:** if you installed a copy on your startup disk, click **Remove Install…**
  from the Guest Tools copy or drag `SheepStation Settings` out of `System Folder:Control Panels`
  (or `System Folder:Apple Menu Items`) into the Trash. No extensions, INITs, or preferences files
  are installed.
- **SheepStation Agent:** drag `SheepStation Agent` out of `System Folder:Startup Items` to the
  Trash and restart Mac OS 9, or run **Setup Agent** from Guest Tools and choose **Remove**.

## Automation (MCP)

SheepStation includes an opt-in local **Model Context Protocol (MCP)** server so desktop AI clients
(such as Claude Desktop, Cursor, or Codex) can inspect UI structure, capture frames, send input,
or run allowlisted Guest Agent actions when you explicitly allow it.

- **Off by default per Mac:** Nothing listens until you enable **Allow automation (MCP)** in
  **Mac Settings -> Automation (MCP)** for at least one Mac.
- **Local-only transport:** Paired clients connect via `SheepStation.app/Contents/MacOS/mcp-stdio-bridge`
  over a private user-only (`0600`) Unix socket. No TCP or HTTP port is opened.
- **Pairing tokens:** Open **SheepStation -> Settings... -> Automation (MCP)** and click **Pair New
  Client...** to create a client label and one-time `ssmcp_v1_...` token.
- **Separate consent prompts:** Each client starts with zero permissions and must ask per Mac and
  per capability: **Observe UI structure** (window titles, menus, controls, process list), **Share
  screen content** (kept separate because screenshots can show open documents), **Control keyboard
  and mouse**, **Run Guest Agent actions** (`open`, `activate`, `quit`, `list Finder windows`),
  **Control Mac lifecycle** (pause, snapshot, restart, shut down), **Read files in Mac OS 9**
  (folders and files on the Mac's own disks; needs Guest Tools 17 or later), and **Run AppleScript in Mac OS 9**
  (bounded AppleScript execution; refused while a writable Shared Folder is mounted, and `the clipboard`
  returns `-619` in the background agent). Choose **Deny**, **Deny for This Session**, **Allow This
  Session**, or **Always Allow**, which reading files and running AppleScript do not offer. Host
  filesystem paths are stripped from MCP replies, except inside read file contents and AppleScript
  results or error messages.
- **Your input always wins:** Active control shows **Remote Control active** in the Library and
  `[Remote Control: <Client>]` in the running Mac's title bar, with a **Stop Control** button.
  Moving the mouse or typing in the Mac window immediately pauses MCP automation, and **Stop Control**
  ends session permissions to read files and run AppleScript.
- **Audit log and instant revocation:** Every call and refusal is recorded in **SheepStation ->
  Settings... -> Automation (MCP) -> Audit log** (filter by client or Mac, **Export as Text...**,
  or **Clear Log...**). Revoking a client, clicking **Revoke All Clients...**, or turning off
  **Allow automation (MCP)** terminates live sessions immediately (and removes the socket when no
  Mac has MCP enabled).
- **Turning it on while a Mac is running:** Screenshots, input and most other host-side tools work
  immediately. Guest Agent actions (`SheepStation Agent`, optional in Guest Tools), the process list
  and foreground window details need settings applied at launch. Use **Shut Down** and then **Start**;
  **Restart** keeps the same emulator process and does not apply them.

## Performance

The ARM64 JIT translates PowerPC code on demand, with register allocation for integer, scalar
floating-point, and AltiVec vector registers, direct NEON lowering for common AltiVec operations,
and native ARM64 lowering for common scalar floating-point instructions.

### Reported CPU Speed & Disk Transfer Mode (Mac Settings → Advanced)

- **Reported CPU Speed (`cpuclock` pref, default `900` MHz):** Controls the PowerPC clock speed
  advertised via Open Firmware (`clock-frequency`) and `Gestalt('pclk')` (`100`–`2000` MHz; presets
  plus custom MHz). The JIT always runs at full host speed, and the 100 MHz system bus and 25 MHz
  timebase stay fixed so guest timers are unaffected. Defaulting to 900 MHz prevents apps such as
  QuickTime and iMovie from dropping to 1995-era 100 MHz quality paths.
- **Disk Transfer Mode (NewWorld Macs, Mac Settings → Advanced → Storage bus):** Selects how the
  KeyLargo ATA/ATAPI bus moves data between Mac OS 9 and disk/CD images:
  - **Automatic:** Follows SheepStation's defaults (Multiword DMA enabled for both hard drives and
    CD-ROMs on NewWorld Macs).
  - **DMA: Hard disk & CD-ROM (fastest):** Enables Multiword DMA (DBDMA) for both fixed hard disks
    (`NS_M18_ATA_DISK_DMA=1`) and optical drives (`NS_M18_ATAPI_DMA=1`), transferring up to 128 KiB
    per interrupt on Apple Drive Setup disks (`Apple_Driver_ATA`).
  - **Mixed: CD-ROM DMA, Hard disk PIO:** Keeps optical drives on DBDMA and hard drives on PIO.
  - **PIO: Compatibility:** Forces Programmed I/O on both hard drives and optical drives for
    troubleshooting.

## Troubleshooting

- **Black screen on boot:** Check ROM/disk paths and machine family match. Direct-launch prefs ([legacy setup](#legacy-standalone-oldworld-setup-softly-deprecated))
  require an OldWorld ROM; for NewWorld, use SheepStation or `sheep preflight`.
- **Mac OS 9 installer pauses (~10 s) or hangs at "Updating Apple hard disk drivers":** Fast
  emulated Macs can finish Apple's Drive Setup / CleanupApp helper before the installer checks it
  (over half of installs on fast idle hosts; rare on slow/busy ones). The emulator patches this on
  load by default so the installer resumes after its 10-second timer:
  - Tested on universal 9.2.2; US 9.0.4/9.1/9.2.1 share identical code (disc comparison, not tested
    installs); 8.6 lacks it; translated/machine-specific 9.x discs unchecked.
  - Applies only under JIT (disabled with `NS_USE_JIT=0`). Boot log
    `[INSTALL-PSN-FIX] summary boundary=exit` reports `status=applied` or `status=signature-not-seen`.
  - If stuck >1 minute, stop and reinstall with **Options… → Update Apple Hard Disk Drivers**
    cleared ([SheepStation install steps](../../SheepStation/README.md#install-mac-os-922-on-a-new-disk)).
    `NS_NW_INSTALLER_PSN_FIX=0` disables the patch (developer details: [DIAGNOSTICS.md](DIAGNOSTICS.md)).
- **Slow/sticky/"steppy" captured mouse:** Booting an **installer CD** (minimal System with only
  AppleTalk + Startup Disk and **no Mouse control panel**) leaves Mac OS pointer tracking unapplied.
  1. Boot a full Mac OS 9 installation, not the installer CD.
  2. Adjust guest **Control Panels → Mouse → Mouse Tracking** first.
  3. Only then tune host `mousegrabscale` (very high values make the pointer step per Mac OS tick).
  Context: emulated ADB mice cap at ±63 units/report authentically.
- **No network:** Check the [launcher connection and guest TCP/IP settings](#connect-mac-os-922-to-the-internet).
- **`https://` sites won't open in Navigator or IE5:** see the SheepSSL
  [troubleshooting list](#troubleshooting-sheepssl).
- **AppleTalk startup policy:** `fastappletalk` defaults to `true`, shortening the interval between
  the 5 `GetMyZone` discovery attempts from 500 to 50 ms (~2.7 s faster startup; TCP/IP and Open
  Transport stay normal). The ~300 ms window can miss real/slow AppleTalk routers; set
  `fastappletalk false` for bridged/VDE AppleTalk or original cadence. Fails closed outside the
  AArch64 PPC JIT (retaining Apple's interval). SheepStation exposes this at **Mac Settings →
  Networking → AppleTalk startup** (explicit saved preferences persist).
- **Slow performance:** Ensure JIT is active (no `NS_USE_JIT=0`); `jNK`/`jRAM` in stderr heartbeat
  should show millions of blocks/s.
- **Game hangs on launch or won't quit to Finder:** NewWorld services Sound Manager
  `SndPlayDoubleBuffer` pull callbacks by default. Compare `NS_M18_AUDIO_REFILL=0` (keeping
  `[AUDIO-AWACS-REFILL]` from the boot log) to isolate regressions;
  `NS_M18_AUDIO_NATIVE_PASSTHROUGH=1` is the legacy silent escape hatch for differential diagnosis.
- **Standalone instance says disk is already in use:** Never run two processes against one writable
  image (SheepStation and `sheep boot` isolate media; `ss-slot-boot.sh` isolates prefs/ports while
  caller-supplied `NS_M18_ATA_IMAGE` stays shared unless `--clone-ata` or a private image is used).
  Verify the exact owned PID and send `SIGTERM` first (escalating only that PID). Never kill by
  name. `ss-reap.sh` cleans orphaned slot leases while leaving healthy wrappers alone.

### Diagnosing a "?" boot disk

A flashing **`?` floppy** means classic Mac OS found no bootable System, possibly because another
SheepShaver holds the same writable image:

```bash
pgrep -lf SheepShaver       # inspect executable paths and arguments; do not kill by name
```

Match slot PIDs via `/tmp/ss-slots/slotN/lease` (or executable/args/image for direct runs) and stop
only that exact PID with `SIGTERM` first (`ss-reap.sh` repairs stale leases while sparing healthy
wrappers). If `pgrep` is empty yet `?`-hangs persist after many session launches, macOS's
graphics/VBL timer has degraded — **log out/in or restart**. The E2E harness preflights its image
and refuses (never kills) a held process.

### Bug reports and personal information

**Create Bug Report…** (from Help or the selected Mac's actions) saves a ZIP in the Mac's VM
folder. SheepStation substitutes `<redacted-path>` for absolute Unix paths in the exported profile
and prefs values, including media paths and their filenames. The source profile, prefs and logs
stay intact.

The report also masks the emulator path and looks for literal paths in the boot log, graphics
summary, inspector snapshot and other free-form text. It recognizes paths from the profile and
prefs, the current home, VM and run folders, and conventional host roots such as `/Users`,
`/Volumes` and `/private`. It masks a complete configured filename even when it contains quote or
bracket characters. Quotes, parentheses, angle brackets, square brackets and braces can frame a
value; for other framed filenames, the first closing character ends the value. If an unquoted
filename could continue after a space or punctuation, masking can extend to the end of the line.
Web URLs keep their internal semicolons and end at their surrounding frame. A file-open warning can
still show a recognized system error such as `Permission denied`.

Review the whole ZIP before attaching it. Arbitrary paths outside those roots, escaped or encoded
paths, VM and volume labels, other log content, and anything visible in screenshots can still
disclose personal information. Logs opened directly through **Show VM Files** or a `sheep boot` run
directory are the original files; remove personal information from any copy you share.

## Prefs Reference

### Syntax

One `key value` per line (`#` or `;` comments). Integers accept `K`, `M`, `G` suffixes and `0x` hex.

### Common Settings

| Key | Type | Default | Description |
|-----|------|---------|-------------|
| `rom` | path | — | Path to the Mac OS ROM file (OldWorld, or a NewWorld `Mac OS ROM`) |
| `disk` | path | — | Path to disk image (repeat for multiple disks) |
| `ramsize` | int | 16M | Guest RAM size (e.g., `256M`) |
| `screen` | string | `win/640/480` | Display: `win/W/H` or `dga/W/H` |
| `nosound` | bool | false | Disable audio |
| `nocdrom` | bool | false | Disable CD-ROM |
| `bootdriver` | int | 0 | Boot device: `0` = hard disk, `-62` = CD-ROM |
| `ether` | string | — | Network: `slirp` for NAT, an interface name, or `vde:<dest>` for a VDE switch (see Networking) |
| `sheepssl` | string | (unset = `auto`, on by default) | SheepSSL secure websites for Navigator 4.77 and IE5 (`on`, `off`, or `auto`; `true`/`false` accepted), in builds configured `--with-sheepssl` and only with `ether slirp`. `auto` follows the build default (`SHEEPSSL_PRODUCT_DEFAULT_ON`, `1` in `--with-sheepssl` builds; `#3757`); `NS_SHEEPSSL=0`/`1`/`auto` overrides per run. See [Secure websites (SheepSSL)](#secure-websites-sheepssl). |
| `sheepssl_simplify` | string | (unset = `auto`, on by default) | Simplify modern secure web pages for classic browsers while SheepSSL runs (`on`, `off`, or `auto`; `true`/`false` accepted). `auto` follows `SHEEPSSL_SIMPLIFY_PRODUCT_DEFAULT_ON` (`1`; `#47`); `NS_SHEEPSSL_SIMPLIFY=0`/`1`/`auto` overrides per run. See [Simplified pages](#simplified-pages). |
| `printer` | string | (unset = `auto`, on by default) | SheepStation PDF printer (`on`, `off`, or `auto`; `true`/`false` accepted), only with `ether slirp` (Internet NAT). Receives RFC 1179 LPR jobs on `10.0.2.2:515` and converts PostScript to PDF via Ghostscript (`gs` on `PATH`, or SheepStation's optional on-demand converter at `~/Library/Application Support/SheepStation/tools/ghostscript/bin/gs`, overridable via `NS_PRINTER_GS_DIR`), falling back to `.ps` if `gs` is absent or fails. `NS_PRINTER=0`/`1`/`auto` overrides per run. |
| `printer_dir` | path | `~/Documents/SheepStation Prints` | Host folder where SheepStation PDF printer saves `.pdf` (or fallback `.ps`) output files (`~` expands to `$HOME`; overridden per run by `NS_PRINTER_DIR`). |
| `vncserver` | bool | false | Retired (ignored); kept for compatibility with existing prefs files |
| `nogui` | bool | false | Skip the settings (prefs editor) window at launch, and show guest `DebugStr` messages as a host warning. Does **not** hide the video window — see [the window callout](#window-settings-dialog-and-capture) |
| `jitcachesize` | int | 256M | JIT code cache size (virtual memory, no cost until used) |
| `vncport` | int | 5900 | Retired (ignored); kept for compatibility with existing prefs files |
| `title` | string | `SheepShaver` | Window title so concurrent runs stay distinguishable (JIT stats suffix appended; overridden per run by `NS_WINDOW_TITLE`) |
| `architecture` | string | (unset = `coherent`) | System architecture: `coherent` (default; guest VM on or off) or `newclassic` (experimental; see [New Classic](#new-classic-experimental)). Legacy `routed` is retired and refused at startup. Overridden per run by `NS_ARCHITECTURE`. See [System architecture](#system-architecture). |
| `mousegrabscale` | int | 150 | Captured/relative mouse speed percentage, clamped to 25–400 (`150` = 1.5×; ungrabbed/absolute unchanged) |
| `mouseedgerelease` | bool | true | Release captured input by pushing pointer off a screen edge (see [Display, resolution and input](#display-resolution-and-input)) |
| `mouseedgedwell` | int | 250 | Sticky edge dwell (ms) before pushing counts, preventing accidental release on fast arrival |
| `mouseedgepush` | int | 80 | Required push strength in guest pixels (pressure drains continuously, requiring sustained speed rather than resting pressure) |
| `adbpollhz` | int | 0 | **Advanced.** NewWorld ADB poll rate in Hz (`0` = device autopoll ~91 Hz, recommended; nonzero values clamp at device rate to slow polling, or `-1` to disable; lower values degrade input — see `DIAGNOSTICS.md`) |
| `dynamic_resize` | bool | false | Ask Classic Mac OS to follow settled running Mac window resizes via nearest mode (enabled on new SheepStation Display Macs; existing choices kept; R100 and standalone profiles stay fixed unless enabled) |
| `video_mode_list` | string | `legacy` | Available resolutions: `legacy` caps the list below startup size; `full` advertises every host-fitting catalogue mode (new SheepStation VMs use `full`) |
| `altivec` | bool | true | Advertise AltiVec (`'ppcf'` gestalt; JIT always compiles AltiVec→NEON, OldWorld lacks gestalt without it). Default on — see caveat below |
| `autorepair` | bool | true | Auto-confirm completed unclean-shutdown "Disk First Aid" alert via ADB Return (never dismisses an in-progress repair; override with `NS_AUTO_CONFIRM_REPAIR=0`; see `DIAGNOSTICS.md` for logs and tick-thread polling) |

SheepStation has no BIN/CUE parser; native NewWorld ATAPI accepts read-only, 2,048-byte-aligned ISOs
(`--with-bincue` was a stale BasiliskII option and is removed; multi-track BIN/CUE needs a separate
tested backend).

> **`altivec` caveat.** The AArch64 JIT compiles PPC AltiVec to ARM NEON regardless of this pref
> (nativising hot vector forms; others use the interpreter bridge). `altivec` only
> controls SheepShaver's OldWorld `'ppcf'` Gestalt shim (`emul_op.cpp`, verified on OldWorld:
> AltiVec Fractal Carbon runs its vector kernel through the JIT); NewWorld ROMs register `'ppcf'`
> directly regardless of `altivec false`. Default on (with lazy `MSR[VEC]` switching).
> Under New Classic, AltiVec registers are not saved
> across MP task switches. Where available, SheepStation calls this setting **AltiVec Gestalt
> Shim** under **Mac Settings → Advanced → Expert Settings** (with **Expert mode** on).
> For the detected Mac OS 9.2.2 ROM in Coherent Memory, Settings explains that the ROM advertises
> AltiVec directly. Report vector-app issues on GitHub (dev override:
> `NS_FORCE_ALTIVEC=1`/`=0` for the Gestalt shim).

### Environment variables

Per-run overrides for standalone and `sheep boot` launches. Developer-only and diagnostic `NS_*`
switches (JIT, ROM porting, probes, observers) are in
[DIAGNOSTICS.md](DIAGNOSTICS.md#developer-environment-variables-quick-reference); the complete
generated inventory is [DIAGNOSTIC-INDEX.md](DIAGNOSTIC-INDEX.md).

| Variable | Description |
|----------|-------------|
| `NS_USE_JIT=0` | Force interpreter mode (JIT is on by default) |
| `NS_ARCHITECTURE=coherent`/`newclassic` | System architecture; overrides the `architecture` pref ([details](#system-architecture)). Unset = Coherent Memory (VM on or off; legacy Routed is retired); `newclassic` selects New Classic (experimental). Logged as `[ARCHITECTURE]`. |
| `NS_M18_GUEST_VM_OFF` | Guest Virtual Memory policy. Unset = Mac OS decides on supported 9.2.2 (`v02.28`, Coherent, 128/256/512/768 MB) and VM stays off elsewhere (including 64 MB and 1024 MB); `0` = Mac OS decides; any other value (`1`) = keep VM off. Logged as `[VM-STATE] policy=`. |
| `NS_WINDOW_TITLE=text` | Per-run window title; beats `title` pref (`ss-slot-boot.sh` sets it from `--label` as `slot N · #issue · branch · label`; e2e sets `e2e · #issue · branch · script`). Empty = unset. |
| `NS_M18_AUDIO_REFILL=0` | Opt-out for NewWorld's default callback-backed AWACS `moreRtn` PCM refill (an empty `SoundParamBlock` carrying `moreRtn` reaches SDL; `0` isolates callback regressions and may hang/mute double-buffered games; `=1` enables on legacy profiles). |

## System architecture

The `architecture` setting selects how Mac OS 9.2.2 runs; startup logs report it on `[ARCHITECTURE]`:

| Value | Name | What it is |
|---|---|---|
| `coherent` | **Coherent Memory** (default) | Every Mac memory access goes through one translation that follows Mac OS's own page tables, so the emulator and Mac OS always agree on where memory is. |
| `newclassic` | **New Classic** (experimental) | A rebuilt, lightweight kernel like Apple's Classic environment, with no NanoKernel, Open Firmware or emulated devices. Fast, but ATI acceleration, networking, guest Virtual Memory and other features are missing. It needs a boot disk served through `.Disk`; see [New Classic](#new-classic-experimental). |

Coherent Memory is the default (runs 9.2.2 with VM on or off; other NewWorld ROMs run with VM off
best-effort; legacy `routed` is retired and falls back to Coherent at startup). From CLI/prefs,
use `architecture newclassic` or `NS_ARCHITECTURE=newclassic`.

**In SheepStation**, set per Mac while stopped in **Mac Settings → Advanced → System architecture**
(unset = Coherent Memory, saved per Mac and copied by **Duplicate**; `newclassic` writes
`architecture` for `source=pref` while Coherent writes `source=default`; SheepStation ignores
`NS_ARCHITECTURE`). New Classic is offered only for installed 9.2.2 system disks with VM off and
launches via `newclassic-product-v0228` attaching the Mac's **own system disk** read-write through
`.Disk` (CD/DVD, work/removable disks, shared folder, ATI graphics, and remembered PRAM stay
unattached; PRAM store stays untouched for Coherent; see [New Classic](#new-classic-experimental) below).

### New Classic (experimental)

Opt-in architecture modelled on Apple's Classic environment: runs the retail Mac OS 9.2.2 ROM
(`v02.28`) with **no NanoKernel, no Open Firmware/Trampoline, and no emulated device models**. A
host PseudoKernel handles 68k kernel and Multiprocessing calls while the host handles disk, video,
PRAM, Egret/Cuda power, the 60 Hz tick, and ADB input directly.

Enable via `architecture newclassic` in prefs, `NS_ARCHITECTURE=newclassic`, **Mac Settings →
Advanced → System architecture** (described above), `machine newclassic`, or the
launcher profiles (which boot private per-run copies):

```sh
SheepShaver/tools/sheep boot --profile newclassic-iso-922    # 9.2.2 installer CD, read-only
SheepShaver/tools/sheep boot --profile newclassic-disk-922   # private copy of an installed 9.2.2 disk
```

Both profiles attach the boot disk via the `.Disk` driver (`NS_II_BOOT_DISK_HLE=1`, image in
`NS_M18_ATA_IMAGE`; read-only unless `NS_PK_DISK_RW=1`). SheepStation's launch
(`newclassic-product-v0228 --system DISK`) writes the Mac's real disk after taking an APFS
snapshot (see [New Classic APFS snapshots](#new-classic-apfs-snapshots)); run by hand, make your own copy first.

Measured results: boots installer CD and installed 9.2.2 disk to Finder with extensions on, opens
apps, passes 30-minute idle, Disk First Aid, Shut Down sound, and clean Shut Down; mouse movement,
clicks, double-clicks, and drags work in SheepStation. With no display interrupt, the host
runs the cursor task on the 60 Hz tick (`[PK-DEV] cursor task`). Reached Finder in ~0.55× the
default architecture's CPU time (measured on PK-13 before WP3/WP4). Subsequent updates added
host-side AltiVec vector-register save/restore across context switches, ExtFS shared folder
with unit-62 Shut Down safety, single-volume runtime `.Disk` attach, and paravirtual
`slirp` Ethernet (DHCP/HTTP/Shut Down verified on `newclassic-disk-922`).

Known gaps:

- no ATI Rage 128 acceleration (not in New Classic's device tree);
- no USB; VDE/AppleTalk networking and SheepStation app-launched ExtFS/Ethernet remain unverified;
- guest virtual memory unavailable;
- mounts only the first HFS partition; no CD drive (`.AppleCD`);
- broad app compatibility remains unverified (Photoshop 7.0.1 VM-off still faults at `0x55590000`,
  ruled out as a vector-register clobber bug);
- 60 Hz tick averages 60 Hz but jitters (strict clock checks fail);
- unserved kernel calls stop with `[PK] UNIMPLEMENTED`; a 68k dead-spin or 60 s without new 68k
  progress stops with `[PK] PARK`.

New Classic switches (all default on there): `NS_PK_VBL=0` (VBL rail),
`NS_PK_ALT_PREEMPT=0|delay` (preemption), `NS_PK_ARENA_JIT=0` (run 68k emulator in interpreter),
`NS_PK_ROM_HISHADOW=0` (ROM high window). See [DIAGNOSTIC-INDEX](DIAGNOSTIC-INDEX.md) under
`NS_PK_*`.

#### New Classic APFS snapshots

Since 2026-11-07: New Classic writes the real disk, so SheepStation takes an instant APFS clone
(`newclassic-snapshot.dsk`) before each start and refuses to launch if the volume lacks APFS or
free space (no un-snapshotted writes or slow full copy):

- **One snapshot per Mac:** each New Classic start replaces the previous snapshot (guest Restart
  keeps the current session's snapshot).
- **Revert:** shut down, choose **Mac Settings → Advanced → System architecture → Revert to before
  last New Classic session…**, and confirm; restores the snapshot and discards later changes
  (including Coherent edits), consuming the snapshot.
- **Delete Snapshot…** removes it without touching the disk. Coherent starts leave it untouched;
  **Duplicate** does not copy it. Not a backup (same volume — use **Back Up** in Storage).

## Legacy standalone OldWorld setup (softly deprecated)

Direct SheepShaver/prefs recipe for Mac OS through 9.0.4 (for NewWorld 9.2.1–9.2.2, use
SheepStation or `SheepShaver/tools/sheep` with a NewWorld profile). SheepStation automatically
discovers `v02.28` from boot media (with optional overrides in **Advanced: use a different ROM** and
**Mac Settings → ROM & Compatibility**; `v02.24`/`v02.27` still need supported manual overrides and
do not widen OS/VM pairings — see
[SheepStation task guide](../../SheepStation/README.md#automatic-newworld-rom-selection)). OldWorld
follows the supplied-ROM setup below:

1. **Get a ROM**: You need an OldWorld Power Mac ROM (e.g., `Mac OS ROM 1.1`).
   Place it somewhere accessible, e.g., `/Users/Shared/macemu/`.

2. **Get a disk image**: Create one with `dd` or use an existing `.dsk` file
   with Mac OS 8.1–9.x installed.

3. **Configure** `~/.sheepshaver_prefs`:
   ```
   # ROM and disk
   rom /Users/Shared/macemu/Mac OS ROM 1.1.rom
   disk /Users/Shared/macemu/macos86.dsk

   # Hardware
   ramsize 256M
   screen win/1024/768
   nosound false

   # Networking (outbound NAT via slirp)
   ether slirp

   # Boot from hard disk (not CD)
   bootdriver 0
   nocdrom true
   ```

4. **Run**: `./SheepShaver` from `src/Unix/`.

## Building, testing and engine internals

This material moved out of the handbook to the documents that own it:

- <a id="building-from-source"></a><a id="video-backend-sdl3-default-sdl2-opt-out"></a>**Building
  from source**, including the SDL3 video backend and VDE build notes:
  [Getting Started, configure and build](../../docs/GETTING-STARTED.md#configure-and-build). Gate
  selection, test harness usage and debugging workflow: [CONTRIBUTING.md](../../CONTRIBUTING.md)
  and [docs/TESTING.md](../../docs/TESTING.md).
- <a id="performance"></a>**JIT register allocators** (GPR and FP): the
  [AArch64 JIT runtime contract](AARCH64_JIT_RUNTIME_CONTRACT.md#4-gpr--fp-register-model).
- **Developer environment variables**:
  [DIAGNOSTICS.md](DIAGNOSTICS.md#developer-environment-variables-quick-reference) (user-facing
  ones are [above](#environment-variables)).
- <a id="rpc-guest-memory-inspection"></a>**RPC guest memory inspection**:
  [DIAGNOSTICS.md](DIAGNOSTICS.md#rpc-guest-memory-inspection).
- <a id="physical-write-observer-range"></a>**Physical write observer range** and the other
  default-off research observers: [DIAGNOSTICS.md](DIAGNOSTICS.md#physical-write-observer-range).
- <a id="benchmarking"></a>**Benchmarking** (`make bench` A/B, Speedometer baseline,
  `make e2e-bench`): [BENCHMARKS.md](../../docs/BENCHMARKS.md#quick-commands).
