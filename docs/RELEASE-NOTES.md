# SheepStation release notes

<!--
Status: Active. Owner: the maintainer publishes each release; each known issue links its tracking issue.
Why this doc exists: one plain-language page for someone downloading SheepStation: what it supports,
how to open it, what can still go wrong and what to do about it.
Rewrite when: the next release replaces rc.5. When a known issue's tracking issue closes, remove its
row here in the same PR.
-->

[Download the latest release (`v1.0.0-rc.5`)](https://github.com/khawkins98/SheepStation/releases/tag/v1.0.0-rc.5)
and check the SHA-256 on its release page. Choose the file ending in `-macos-arm64.zip`.
The UnClassic runtime is a separate download. SheepStation includes no Apple ROMs or Mac OS media.

Before replacing the app, shut down your guests, quit SheepStation and back up your Macs.
Keep your existing library in place. If SheepStation reports that storage is busy at startup,
wait for disk activity to finish and try again. If it persists, use **Help → Create Bug Report**.

## In development for Beta 2

In the [Beta 2 assistant](https://github.com/khawkins98/SheepStation/issues/409), **New Mac…**
asks about your disk first. Click **Continue** to choose OS 9.3, Faithful or Legacy.
Both OS 9.3 options use your universal Apple Mac OS 9.2.2 CD and the included companion in
one session. Both discs eject automatically once Finder starts from the hard disk.
Faithful can start a copy of an existing 9.2.2 disk without a CD.

The [two-disc setup guide](../SheepStation/README.md#os-93-setup-in-development-for-beta-2)
covers backups, restart and verification after shutdown. The companion installs OS 9.3 Beta 1.
The downloadable RC5 release below still uses the earlier Library upgrade.

**Older Macs get their own PRAM.** PRAM is the small memory where Mac OS keeps settings such as the
time zone and startup disk. A Mac OS 9.2.2 Mac that never had **Remember PRAM settings** gets it at
its next start, or when you set up OS 9.3 on it, and SheepStation tells you once in the Library
window. Its disks are not changed. Mac OS starts from its factory PRAM settings, so you may need to
set the time zone again once. If SheepStation cannot make the PRAM, for example because the disk is
almost full, the Mac starts as before and the next start tries again. Macs where you chose **Off**
stay Off. While it is off, Mac OS forgets these settings at every restart, the clock can show
12:00 AM while the Mac sleeps (it is right again after waking), and SheepStation OS 9.3 cannot be
installed. Suspended Macs and snapshots from before still open.

## What's new in v1.0.0-rc.5

RC5 is a manual download. In-app update downloads remain disabled for this
ad-hoc-signed release. See [RC4](https://github.com/khawkins98/SheepStation/releases/tag/v1.0.0-rc.4)
for the previous package. `v1.0.0-rc.5` includes zero new benchmark sweeps. The published download
passed its first-open, install and RC4 update checks on a clean virtual Mac on 31 December 2026; a
second physical Mac remains `UNMEASURED`.

- **SheepStation OS 9.3 Beta 1 Upgrade Disc & Installer ([#357](https://github.com/khawkins98/SheepStation/pull/357), [#370](https://github.com/khawkins98/SheepStation/pull/370), [#383](https://github.com/khawkins98/SheepStation/pull/383), [#385](https://github.com/khawkins98/SheepStation/pull/385), [#387](https://github.com/khawkins98/SheepStation/pull/387), [#388](https://github.com/khawkins98/SheepStation/pull/388), [#390](https://github.com/khawkins98/SheepStation/pull/390), [#391](https://github.com/khawkins98/SheepStation/pull/391), [#403](https://github.com/khawkins98/SheepStation/pull/403), [#407](https://github.com/khawkins98/SheepStation/pull/407), [#412](https://github.com/khawkins98/SheepStation/pull/412), [#415](https://github.com/khawkins98/SheepStation/pull/415)).** Bundles the release-pinned **SheepStation OS 9.3 Beta 1 Upgrade Disc** (`SheepStation 9.3` volume), verified against its release-pinned SHA-256 digest before touching a Mac's disk with zero private signing keys or online downloads. A Classic Mac OS 5-step Upgrade Installer wizard (`Welcome`, `Read Me`, `Select Packages`, `Install`, `Done`) installs `OS 9.3 Core` (centered `384x320` C2 `StartupScreen` boot splash card that never overwrites an existing custom `System Folder:StartupScreen`, clean-room **About SheepStation OS 9.3** item in the Apple menu since unmodified Mac OS 9.2.2 `System`/`Finder` files keep *About This Computer* and *Apple System Profiler* reporting 9.2.2 for compatibility, seamless `SheepStation 9.3` purple default tile wallpaper applied automatically when the stock Mac OS 9.2.2 background is untouched across dynamic `'coln'` preference IDs, `SheepStation 9.3 Classic` periwinkle tile, and Read Me), optional native Rust `SheepBatchImage` v1.0.0 in `Applications (Mac OS 9)`, and optional **Stage Guest Tools 17 Disc on Next Boot**. Existing files, preferences, applications, and Apple `System`/`Finder` files remain untouched, backed by crash-recoverable SheepPkg v2 journaling and a persistent trust store (`sheepstation-sheeppkg-trust/1`) with monotonic rollback epoch and key revocation enforcement. Duplicated, Spare, and restored copies of OS 9.3 Macs start cleanly ([#403](https://github.com/khawkins98/SheepStation/pull/403)), an **OS 9.3 Beta 1 Upgrade Ready** callout appears while a newly installed Mac is running, and upgrade eligibility refreshes immediately when the Mac shuts down or snapshots change ([#407](https://github.com/khawkins98/SheepStation/pull/407)).
- **Per-Mac capability profile, 3-tier New Mac wizard, Spare Mac, and Clone & Upgrade ([#350](https://github.com/khawkins98/SheepStation/pull/350), [#358](https://github.com/khawkins98/SheepStation/pull/358), [#369](https://github.com/khawkins98/SheepStation/pull/369), [#374](https://github.com/khawkins98/SheepStation/pull/374), [#406](https://github.com/khawkins98/SheepStation/pull/406), [#408](https://github.com/khawkins98/SheepStation/pull/408)).** Adds a persisted per-Mac capability profile (`enhanced` vs `faithful`) checked at launch and enforced on snapshot save/restore (Hybrid, WebView, UnClassic, MCP, and Shared Folders remain separately opt-in and off by default). Updates the New Mac assistant to three Mac experience tiers: **SheepStation OS 9.3 (Recommended)** (starts from a universal Mac OS 9.2.2 installer ISO or imported 9.2.2 system disk, then applies the built-in Upgrade Disc from the Library; there is no separate OS 9.3 install disc, clarified directly on Step 2 in [#406](https://github.com/khawkins98/SheepStation/pull/406)), **Classic Mac OS 9.2.2 (Faithful / RC4 experience)**, and **Older Classic Mac OS 8.6 / 9.0 (Legacy / Advanced)**. Switching **Control Panels -> Startup Disk** to the standalone target hard disk during installation now automatically confirms the installed system once Mac OS 9.2.2 reaches Finder ([#408](https://github.com/khawkins98/SheepStation/pull/408)). Adds cold-boot disposable **Spare Mac** (**New Spare Mac…**, turning off camera, microphone, networking, redirects, clipboard, shared folders, seamless mode, and automation, with change-tracked **Discard Spare Mac…** confirmation) and **Clone & Upgrade to OS 9.3…** to copy an installed Faithful Mac OS 9.2.2 Mac into an independent Enhanced copy and launch the Upgrade Installer.
- **Window and setup UX polish ([#410](https://github.com/khawkins98/SheepStation/pull/410)).** Removes the Seamless Mode button from the SDL3 Mac window toolbar to prevent accidental window detaches (**View -> Seamless Mode** remains in the macOS menu bar).
- **Guest Tools 17 and Automation (MCP) improvements ([#343](https://github.com/khawkins98/SheepStation/issues/343), [#355](https://github.com/khawkins98/SheepStation/pull/355), [#359](https://github.com/khawkins98/SheepStation/pull/359), [#371](https://github.com/khawkins98/SheepStation/pull/371), [#376](https://github.com/khawkins98/SheepStation/pull/376), [#386](https://github.com/khawkins98/SheepStation/pull/386), [#389](https://github.com/khawkins98/SheepStation/pull/389)).** In Guest Tools 17, `agent_open` brings opened apps and documents in front of the Finder (re-run **Setup Agent** from Guest Tools 17 to update an existing Mac). MCP menu and UI actions gain measured menu tracking, first-open submenu selection (`submenu_item_title`), `select_popup`, `click_control`, `wait_for`, verified action reporting (`verify`), untitled/captioned 9.2.2 pop-up recognition, `capture_frame` `max_width` and `since`/`signature` deduplication, and `ui_snapshot` `scope: "front_window"`. The new tool `agent_read` lists folders and reads files on the Mac's own disks and never changes them ([#389](https://github.com/khawkins98/SheepStation/pull/389)). It needs its own permission, **Read files in Mac OS 9**, which covers the System Folder, so it can include mail and saved passwords. There is no Always Allow: it ends when the Mac stops or on **Stop Control**. Settings now also lists permissions given for one session, and `held_menu_select` works on items that only look disabled until their menu opens. Every public MCP tool except `list_macs` now enforces per-capability permission, and four redundant tools (`capture_region`, `volume_list`, `extfs_list_roots`, `input_button`) were folded into existing tools.
- **Engine and Core99 lab updates ([#352](https://github.com/khawkins98/SheepStation/pull/352), [#356](https://github.com/khawkins98/SheepStation/pull/356), [#368](https://github.com/khawkins98/SheepStation/pull/368)).** Delivers NewWorld nanokernel interrupts via checked physical `SPRG3` table lookups and prevents a JIT livelock on unresolved decrementer (`DEC`) interrupts, while adding default-off experimental Core99 single-CPU G4 topology (`NS_EXPERIMENTAL_CORE99_G4=1`, double-gated under `enhanced` capability) and opt-in MPC7400 TAU thermal polling.

## What's new in v1.0.0-rc.4

RC4 is a manual download. In-app update downloads remain disabled for this
ad-hoc-signed release. See [RC3](https://github.com/khawkins98/SheepStation/releases/tag/v1.0.0-rc.3)
for the previous package.

- **Native Rust launcher and leaner self-contained app ([#168](https://github.com/khawkins98/SheepStation/pull/168), [#175](https://github.com/khawkins98/SheepStation/pull/175), [#177](https://github.com/khawkins98/SheepStation/pull/177), [#180](https://github.com/khawkins98/SheepStation/pull/180), [#181](https://github.com/khawkins98/SheepStation/pull/181)).** `SheepStation.app` now launches `SheepStation Machine.app` directly from a shared, Tauri-free Rust core with kernel file-lock (`flock`) lease custody and native HFS+/APM/ATA disk helpers, retiring the ~39 MB bundled CPython runtime and shell wrapper scripts from packaged releases.
- **Opt-in Automation (MCP) and Guest Tools 15 ([#168](https://github.com/khawkins98/SheepStation/pull/168), [#178](https://github.com/khawkins98/SheepStation/pull/178)).** Adds a local-only Unix-socket MCP server (off by default per Mac; no listener exists while off) with bundled `mcp-stdio-bridge`, one-time pairing tokens, per-capability consent separating screen sharing from UI structure, visible **Remote Control active** status that pauses immediately on physical mouse or keyboard input, host path redaction, compile-time exclusion of dev-only tools, and an exportable audit log. **Guest Tools 15** expands to 17 components (16 wizard entries), adding the optional, unchecked-by-default **SheepStation Agent** for cooperative host-armed automation alongside **Hosted OpenGL Preview**.
- **Round 3 ARM64 JIT optimizations and far-link veneers** ([#196](https://github.com/khawkins98/SheepStation/pull/196), [#204](https://github.com/khawkins98/SheepStation/pull/204), [#206](https://github.com/khawkins98/SheepStation/pull/206), [#300](https://github.com/khawkins98/SheepStation/pull/300)). The JIT compiles longer runs of code in one piece, keeps comparison results at hand through more loops, no longer drops to the slower interpreter when a multi-register load or store crosses a memory page, and links compiled blocks more than 128 MiB apart through midpoint veneers. In paired Round 3 runs on Mac OS 9.2.2 with Virtual Memory on, Rounds 2 and 3 together raised the median CINEBENCH 2003 score from 348 to 368 CB-CPU and cut startup to Finder from 20.0 to 18.9 seconds; with far-link veneers on SheepStation Display, the December 29 sweep reached 12.45 seconds to Finder and 380.0 CB-CPU. See the [Round 3 benchmarks](BENCHMARKS.md#december-26-round-3-polish-and-cumulative-quiet-host-ab) and [SheepStation Display sweep](BENCHMARKS.md#december-29-sheepstation-display-sweep).
- **Round 2 ARM64 JIT optimizations** ([#192](https://github.com/khawkins98/SheepStation/pull/192)). The JIT now keeps more values in registers across loop iterations, handles signed halfword loads with address updates directly, and removes redundant byte swaps from eligible memory copies. See the [Round 2 benchmarks](BENCHMARKS.md#december-25-round-2-jit-optimizations).
- **Faster ARM64 JIT ([#167](https://github.com/khawkins98/SheepStation/pull/167)).** Enables seven Round 1 AArch64 JIT optimizations by default (including out-of-line cold tails for coalesced memory spans, loop condition-register sinking, fused 32-bit immediates, and multiply strength reduction). On Mac OS 9.2.2 (Virtual Memory on), JIT compile time fell 7.6% in Photoshop 7.0.1 and Quake III Arena median frame rate rose 1.4% (125.75 vs. 124.05 FPS). See [BENCHMARKS.md](BENCHMARKS.md#december-22-round-1-jit-optimizations).
- **Engine cleanup and UI polish ([#168](https://github.com/khawkins98/SheepStation/pull/168), [#173](https://github.com/khawkins98/SheepStation/pull/173)).** Removes the retired engine-side VNC server completely in favor of the native SDL3/SHM console, prunes ~65k lines of dead legacy platform code (`dyngen`, x86, MIPS, Windows, X11, GTK, SDL1/2), polishes Settings, Snapshots, Wizard, and MCP dialogs, and preserves seamless drag and resize outlines.
- **Faster Hosted OpenGL Preview ([#248](https://github.com/khawkins98/SheepStation/pull/248)).** Games that use compiled vertex arrays, such as Quake III Arena, now send their geometry in batches instead of one point at a time. Hosted OpenGL Preview is still optional and off by default.
- **Keyboard and mouse ([#207](https://github.com/khawkins98/SheepStation/pull/207)).** Keys and mouse buttons no longer stay held down in Mac OS when you switch to another macOS app, and **Special → Restart** starts with a clean keyboard and mouse state.
- **Smoother fast mouse movement and 16-bit USB relative axes ([#272](https://github.com/khawkins98/SheepStation/pull/272)).** New World Macs now default to signed 16-bit relative HID mouse axes in Report Protocol at 10 ms polling (`usbmouse16bit=true`), while preserving three-byte Boot Protocol reports. Quick mouse flicks reach Mac OS in one step, so the pointer may travel a different distance than before. If it behaves unexpectedly, shut down the Mac and choose **Mac Settings → Mouse & Keyboard → USB Mouse Movement → 8-bit (compatibility)** (`usbmouse16bit=false`). A session saved with the USB mouse in RC3 or earlier also needs the 8-bit setting to resume (saved-state restore requires matching report widths). For 3D mouse-look games such as Quake III Arena, use captured relative mouse mode (**Ctrl+F5** toggles capture and release); a Game Mode toggle and automatic 3D warp detection are tracked post-RC4 in [#288](https://github.com/khawkins98/SheepStation/issues/288).
- **Macs start at their Startup Resolution.** With SheepStation Display or Standard Display, Mac OS 9.2.2 now opens at the size set in **Mac Settings → Display** instead of a larger size. A size you choose in the Mac OS **Monitors** control panel is still remembered. Mac OS forgets a size saved with an earlier version once, so you may need to choose it again.
- **Shared Folders, disks and snapshots ([#184](https://github.com/khawkins98/SheepStation/pull/184), [#185](https://github.com/khawkins98/SheepStation/pull/185), [#186](https://github.com/khawkins98/SheepStation/pull/186)).** Shared Folder items with a slash in their Mac name can be opened, renamed and deleted. Disk requests that run past the end of a disk image, or into the next partition, are refused. Saving a snapshot now reports a failure if the Mac's PRAM settings could not be saved with it.
- **Resume keeps your saved session until it works ([#176](https://github.com/khawkins98/SheepStation/pull/176)).** SheepStation removes a suspended session only after the restarted Mac confirms that it was restored. A failed resume no longer starts a fresh session in its place.
- **Safer copies, restores and resumes.** **Duplicate** now gives the copy its own Work Disk. Going back to a snapshot asks first, and so does resuming a suspended Mac whose disks have changed since you suspended it. A Mac with a data disc left in its drive starts from its own disk.
- **UnClassic recovery ([#201](https://github.com/khawkins98/SheepStation/pull/201)).** If the UnClassic helper stops unexpectedly, its Linux system is shut down too, so its disk can be used again. Restarting Mac OS also resets the emulated hardware more completely.
- **Automation stops when you expect it to ([#189](https://github.com/khawkins98/SheepStation/pull/189), [#199](https://github.com/khawkins98/SheepStation/pull/199), [#269](https://github.com/khawkins98/SheepStation/pull/269)).** Typing and pointer actions stop when the client disconnects, and a request still waiting for your approval is cancelled. **Pause** and **Stop Control** stay in effect if the client reconnects. Clients with **Control keyboard and mouse** permission can also draw precise pointer paths with `input_gesture`; your own mouse or keyboard input interrupts them.
- **When something goes wrong.** **Force Stop** ends a Mac that has stopped responding after about 15 seconds. If SheepStation itself crashes, running Macs keep going so you can save your work and shut down. If mounting a disk on macOS is interrupted, SheepStation releases the leftover mount the next time you import to, export from or attach that disk. A Mac with an interrupted Exchange Disk will not start until you do. If SheepStation cannot tell who is using the disk, it leaves the disk alone.
- **iMovie on ATI Rage 128 Pro ([#275](https://github.com/khawkins98/SheepStation/issues/275)).** iMovie 2.0.1 opens projects, shows the video in its preview pane and exports movies on Macs that use the deprecated ATI Rage 128 Pro adapter. Before, it stopped with a system error as soon as it opened a project.
- **Display brightness and ATI resume** ([#314](https://github.com/khawkins98/SheepStation/issues/314), [#316](https://github.com/khawkins98/SheepStation/pull/316)). Standard Display and SheepStation Display now match ATI Rage 128 Pro colors at every color depth with the default Mac OS gamma (Standard Display will look darker and more accurate than before), and resuming a saved session on an ATI adapter no longer leaves the window black.
- **Host disk and USB floppy isolation** ([#321](https://github.com/khawkins98/SheepStation/pull/321)). A Mac with no floppy configured no longer opens host disks or attached images between 800 KB and 1440 KB at startup or picks up a USB floppy drive automatically.
- **Guest Tools 15 Dock and Time Zone fixes** ([#339](https://github.com/khawkins98/SheepStation/pull/339)). SheepStation Dock opens centered at the bottom, keeps button menus open cleanly, uses Dock submenus, and quits when Mac OS shuts down or restarts. **Set Time Zone** stores a reference city when none is saved and reports if Mac OS did not keep the zone.
- **Faster drawing in Thousands of colors.** SheepStation Display now speeds up filling and copying in 16-bit color, as it already did in Millions.
- **Screenshots and Bug Report Copy Summary** ([#305](https://github.com/khawkins98/SheepStation/pull/305), [#308](https://github.com/khawkins98/SheepStation/pull/308)). **Screenshot** now saves a picture in **Pictures → SheepStation Screenshots** instead of only updating the Mac list thumbnail, and **Copy Summary** in the Mac's **Actions** menu and launch-recovery banner copies system details alongside **Create Bug Report…**.
- **Tighter limits ([#190](https://github.com/khawkins98/SheepStation/pull/190), [#198](https://github.com/khawkins98/SheepStation/pull/198)).** Port forwards into a Mac accept connections only from the same computer. Graphics requests from Mac OS have fixed size and memory limits, and the app passes only supported diagnostic settings to the emulator.
- **Resume, storage and boundary hardening ([#174](https://github.com/khawkins98/SheepStation/pull/174), [#176](https://github.com/khawkins98/SheepStation/pull/176), [#178](https://github.com/khawkins98/SheepStation/pull/178), [#183](https://github.com/khawkins98/SheepStation/pull/183)).** Verifies saved sessions before consuming them, restores Work Disks and Shared Folder delete authority cleanly across resume, keeps live Shared Folder catalog IDs intact after failed leaf creates, and adds bounds and error checks across the engine, app, MCP bridge, and tooling.
- **Unified credits and cleaner audio reporting ([#166](https://github.com/khawkins98/SheepStation/pull/166)).** Consolidates attributions into [`CREDITS.md`](../CREDITS.md) (shown in **Help → Third-Party Acknowledgements…**) and reports Mac OS 9's single emulated speaker without dummy microphone, line-in, or modem inputs (the opt-in macOS microphone bridge is unchanged).

## What's new in v1.0.0-rc.3

RC3 is available as a manual download. In-app update downloads remain disabled for this
ad-hoc-signed release. See [RC2](https://github.com/khawkins98/SheepStation/releases/tag/v1.0.0-rc.2)
for the previous package.

- **SheepStation Display.** New Macs use accelerated 2D QuickDraw by default. Upgrading to Guest Tools 13 leaves Hosted OpenGL Preview off. If you enable it, turn it off before saving or restoring a live session.
- **Games with Virtual Memory on.** SheepStation now returns to compiled game code after OpenGL calls when Mac OS 9 maps that code above physical RAM. In the [Quake III test](BENCHMARKS.md#quake-iii-with-virtual-memory-on), the same demo ran at 139.90 FPS instead of 31.25 FPS. This fix is automatic. Hosted OpenGL Preview remains optional.
- **iMovie export.** The JIT adapts to changes in floating-point mode. The [five-second test clip](BENCHMARKS.md#december-21-imovie-retest) exported in 3.67 seconds on average, down from 9.74 seconds on the earlier source build.
- **Small windows.** Shrinking the SDL3 window keeps the entire desktop visible, including the menu bar and corners.
- **Japanese filenames.** With MacJapanese selected on macOS, Shared Folders distinguish names such as ア and ヂ. Shortened names keep double-byte characters together.
- **Exchange Disk.** Importing a file checks its data and resource forks and the Finder type and creator. If verification fails, the previous disk stays active.
- **Guest Tools.** The release build checks the contents of every program and verifies that each setup choice opens the intended tool. Rebuilding after an icon edit refreshes the artwork.
  [Rebuilding unchanged tools](https://github.com/khawkins98/SheepStation/pull/145) no longer prompts you to update from version 12 to version 12.
- **Snapshots and resume.** The engine now [reconnects shared folders, keyboard input and the saved display](https://github.com/khawkins98/SheepStation/pull/148). When the classic disk driver is open with no media attached, [repeated restores reuse it](https://github.com/khawkins98/SheepStation/pull/149) so more disks can be attached later. The snapshot format is unchanged. Engine tests passed, including restores at matching and changed resolutions. Testing the packaged app on a second Mac is still pending.
- **PowerPC emulation.** A handoff to the interpreter during a memory operation could leave a jump in a PowerPC loop without a destination. The JIT now rejects that incomplete code before it can run. The [three performance experiments](dev/OPTIMIZATION-STATUS.md#opt-in-decisions) in [#150](https://github.com/khawkins98/SheepStation/pull/150) remain off by default.

- **Setup and storage.** Installer snapshots restore the system disk to its original slot. A newly
  imported Mac OS 9.2.2 system can attach a Work Disk on its first boot. Stopping a Mac clears
  temporary Guest Tools and Guest Services discs.
- **Sheep Apps.** Find CueSheet and SheepDisk under **Software Library → Apps & Utilities** or
  through Help. This release offers the trusted local disc picker in Guest Services.

**RC2 caution.** In RC2, removing UnClassic or reinstalling over an incomplete runtime can erase Linux files and app settings. To stop using it temporarily, shut down the Mac and turn off UnClassic in Mac Settings. Leave the runtime installed.

The [UnClassic recovery fix](https://github.com/khawkins98/SheepStation/pull/146) on main moves the old runtime into a private `UnClassic Recovery …` folder in
`~/Library/Application Support/SheepStation/tools/` before removal or replacement.
The previous disk stays in `unclassic/debian/appliance.qcow2` inside that folder.
A fresh install does not import it automatically. Keep the folder until you have recovered any files you need.

## What works

- **Mac OS 9.2.2, from your installer CD.** Supply a disc image of the universal Mac OS 9.2.2
  install CD (localized 9.2.2 discs and MacOS9Lives "Unsupported G4s" discs are also accepted); no
  separate ROM file is needed, because SheepStation reads the ROM from the installer and checks it
  before creating anything. Which image is accepted, and how to check one:
  [INSTALLER-MEDIA.md](INSTALLER-MEDIA.md). SheepStation never ships Apple ROMs or Mac OS media.
- **Apple silicon Macs with macOS 26.2 or later.** There is no Intel or universal build. Release
  packaging pins the minimum to macOS 26.2 and verifies every bundled binary
  ([how it is checked](../SheepStation/DEVELOPMENT.md#packaging-licences-and-limits)).
- **One self-contained app.** The emulator, its libraries, native Rust launcher, MCP stdio bridge,
  and archive tools are inside `SheepStation.app` (with no bundled Python runtime needed since RC4),
  so Mac OS 9.2.2, Work Disks, Shared Folders, and Software Library unpacking work without Homebrew
  or a source checkout. Only optional **VDE Bridge** networking needs a separate `vde_switch` process.

Older Classic Mac OS releases (System 7.5 to Mac OS 9.0.4) remain in the app under **Advanced**,
on a best-effort basis
([support policy](newworld-boot/BOOT-PAIRING-MATRIX.md#soft-deprecation-policy)).

## What's new in v1.0.0-rc.2

- **UnClassic (opt-in Debian 13 Linux apps inside Mac OS 9 windows).** Install the optional
  checksum-verified Debian 13 ARM64 runtime (~678 MiB / ~711 MB) in **SheepStation → Settings…** or
  **Mac Settings → UnClassic**, enable UnClassic on an installed Mac OS 9.2.2 Mac (Coherent Memory,
  128 MB+ RAM), and launch pre-installed Firefox and Geany or install Flathub apps like GIMP on
  demand from **Software Center** inside native Platinum windows with clipboard sharing,
  drag-and-drop, and automatic 5-minute idle shutdown.
- **Guest Tools 12 (15 utilities).** Adds **Direct Pointer** (smooth 1-to-1 mouse tracking via the
  `SheepStation Pointer` extension), the optional floating **SheepStation Dock**, a **Review**
  confirmation checklist with single combined Restart, Finish Installation auto-launch, checksum
  upgrade notifications, and the 3-tab in-guest **SheepStation Settings** control panel.
- **Whole-machine Snapshots, `Suspend & Close`, and Finder Hibernate.** Save immutable snapshots
  (**Machine → Save Snapshot**), hibernate and resume (**Machine → Suspend & Close**), or choose
  **Special → Hibernate** inside the Mac OS 9 Finder (~2.1 s APFS restore). Snapshots and suspended
  Macs restore across compatible SheepStation updates automatically.
- **Faster graphics & CPU (`#15 Phase 4`).** A direct 2D graphics path and faster JIT lowering
  double QEMU's MacBench 5.0 Graphics score (`32,015`, `2.06×`), lift Processor (`9,494`, `1.84×`),
  score `350 CB-CPU` in the two-run CINEBENCH 2003 test (`6.25×` QEMU) and `23,001` in Speedometer Math
  alongside ~35× faster AltiVec vector math
  ([README Performance](../README.md#performance) and [BENCHMARKS.md](BENCHMARKS.md)).[^spread-boot][^spread-apps]
- **Up to 1 GB Mac Memory & localized installers.** Choose **768 MB** (Virtual Memory on or off) or
  **1024 MB** (Virtual Memory off, matching real 1 GB Power Macs) in **Mac Settings → Mac Memory**,
  and install from localized non-English Mac OS 9.2.2 CDs (including Japanese Shift-JIS and
  Traditional Chinese Big5).
- **Live multi-root Shared Folders & fixed `Unix` mounting.** Mount extra host folders live while
  Mac OS 9 is running (**Additional Shared Folders (Live Mounts)**: read/write or read-only)
  alongside the primary Shared Folder, fixing the `rc.1` unit-62 conflict with `.AppleCD`.
- **Direct PDF & macOS CUPS printing.** Print from stock **LaserWriter 8** straight to PDFs in
  `~/Documents/SheepStation Prints/` (with optional Preview auto-open and one-click ~12 MB
  Ghostscript converter download) or click **Print…** on the notification to forward straight to any
  macOS CUPS printer (**Print to macOS Printer**).
- **Power Mac audio, opt-in microphone & QuickTime webcam.** Adds KeyLargo Screamer audio (fixing
  the `rc.1` QuickTime pause bleed), opt-in macOS microphone recording (`.AppleSoundInput`), and an
  opt-in QuickTime webcam bridge (`Setup Webcam` in Guest Tools) behind standard macOS privacy
  prompts with live **Disconnect** buttons.
- **SheepSSL simplified pages.** Rewrites modern `https://` pages into clean HTML 4 for Netscape
  4.77 and Internet Explorer 5 with WebP/AVIF image conversion and a one-click **View original**
  bar (on by default; toggle in **Mac Settings → Networking**).
- **PowerBook mode, Seamless Mode, USB gamepads & macOS polish.** Boots MacBooks as a PowerBook G4
  with Control Strip battery telemetry and ~1.5% asleep CPU use, adds opt-in **Seamless Mode**,
  32×32 color cursors, USB gamepads, JIS/ISO keyboard support, **Command-Q** quit confirmation while
  Macs are running, **Help → Third-Party Acknowledgements…**, Finder double-click support for
  `.sheepvm` and `.sheepstation` files, Virtual PC 6.1 (FreeDOS) via G4 little-endian mode, and
  shared-folder/network/snapshot hardening.

For the full commit and alpha-to-rc history, see [CHANGELOG.md](../CHANGELOG.md).

## Secure websites (SheepSSL)

Netscape Navigator 4.77 and Internet Explorer 5 only speak SSL 3.0, which no current site accepts.
SheepSSL answers them on your Mac, connects to the real site with modern encryption, lets macOS
check the site's certificate, and simplifies modern HTML and WebP/AVIF images into clean HTML 4
(with a "Simplified by SheepStation · View original" bar at the top of each page).

It works with **Internet (NAT)** networking and is **Automatic** (on) unless you choose **Off** in
**Mac Settings → Networking** (**Simplify modern web pages** can also be toggled independently).
Install the SheepStation certificate once in each browser from **Insert Guest Tools → Secure Web
Certificate**. It is experimental: secure pages on port 443 only, the padlock shows SheepStation's
certificate rather than the site's, and complex modern web apps still need a modern browser (use
[UnClassic](../SheepStation/README.md#unclassic-debian-13-linux-apps) for Firefox). Full guide:
[Secure websites (SheepSSL)](../SheepShaver/docs/USER-HANDBOOK.md#secure-websites-sheepssl) and
[Simplified pages](../SheepShaver/docs/USER-HANDBOOK.md#simplified-pages).

## Compatibility

- **Upgrading from earlier release candidates:** Replace `SheepStation.app` in Applications and keep
  your Macs in place. If **Mac Settings → CD/DVD** or **Devices → Optical Drive** shows a Guest Tools
  update notice, re-run **Setup Guest Tools** to upgrade to Guest Tools 17 (or use **Stage Guest Tools 17 Disc on Next Boot** in the OS 9.3 Upgrade Installer).
- **Data folders (`v1.0.0-rc.1` onward):** App data lives under
  `~/Library/Application Support/SheepStation` and the ROM cache under
  `~/Library/Caches/SheepStation/roms`. Earlier `SiliconSheep` alpha folders do not migrate
  automatically; move them manually per
  [`SheepStation/README.md`](../SheepStation/README.md#upgrading-from-siliconsheep).
- **Virtual Memory & RAM:** Works at `128`, `256`, `512`, and `768 MB` on Mac OS 9.2.2 with
  **Coherent Memory** and `v02.28` ROM (~11% extra host CPU instructions).[^spread-vm] `64 MB`,
  `1024 MB` (matching real 1 GB Power Macs), **New Classic**, and non-`v02.28` ROMs keep Virtual
  Memory off by default.
- **Snapshots & cross-build restore:** Whole-machine snapshots (`manifest.json` `format_version: 1`,
  `state.bin` `SSVMST01` v1 with TLV section `schema_version: 1`) and suspended Macs can restore across
  compatible builds when wire versions, ROM digest/version, profile, capability mode (`faithful` vs
  `enhanced`), machine form factor, CPU PVR, RAM layout, network mode, and disk SHA-256 digests match
  (fail-closed on mismatch).
  A successful compatibility check does not guarantee a usable display. In an RC2 engine test,
  Mac OS switched from 800×600 to 1024×768 before saving. Restoring the snapshot showed stripes
  and the desktop did not respond. With matching 1024×768 settings, an early RC3 test build also
  restored a Finder snapshot to an unresponsive desktop on the same test disk. Both tests predate the [restore fixes](#whats-new-in-v100-rc3).
  Before upgrading, shut down Mac OS and back up the stopped Mac.
- **Library and bundle formats:** `vms.json` uses `schema: 2`, native NVRAM uses `NSNVRAM1` v1,
  full-state archive/restore uses `NSFSAR01`/`NSFSRS01` v1, Software Update receipts use
  `schema: 2`, Guest Tools uses `sheepstation-guest-tools/1`, `.sheepstation` Mac pointer
  documents use `sheepstation-mac-pointer/1`, the SheepPkg v2 trust store uses
  `sheepstation-sheeppkg-trust/1` with monotonic epoch and revocation enforcement, and the
  unified forward-only Upgrade Disc catalog uses `sheepstation-upgrade-disc/1`. See
  [`PERSISTENT-FORMATS.md`](dev/PERSISTENT-FORMATS.md).

## Opening the app the first time

`v1.0.0-rc.5` is ad-hoc signed and not notarised by Apple yet, so the first time you open a
downloaded copy, macOS shows **"SheepStation.app" Not Opened** with only **Done** and **Move to
Trash**. That can happen with an ad hoc signature. To open it anyway:

1. Click **Done** (not Move to Trash).
2. Open **System Settings → Privacy & Security** and scroll down to the security section. You'll
   see a message that "SheepStation.app" was blocked. Click **Open Anyway**.
3. Confirm with **Open Anyway** again if asked, and enter your password or use Touch ID.

macOS remembers this, so later launches open normally. After you replace the app with a newer
release, macOS asks again: repeat the steps above. On macOS 15 and later, the old
Control-click → **Open** shortcut no longer works.

**One more question, later.** The first time a Mac starts from its own disk, macOS asks **Allow
"SheepStation Machine" to find devices on local networks?** Mac OS 9 pauses until you answer, so look
for the question if startup seems stuck. Mac OS 9 starts with either answer. See
[the FAQ](FAQ.md#macos-asks-about-devices-on-local-networks-what-should-i-choose).

**Prefer Terminal?** After moving the app to Applications, this removes the download quarantine
from the whole app in one step:

```sh
xattr -dr com.apple.quarantine /Applications/SheepStation.app
```

Only do either for a copy downloaded from the
[release page](https://github.com/khawkins98/SheepStation/releases/tag/v1.0.0-rc.5), whose
SHA-256 you can compare with `shasum -a 256 SheepStation-v1.0.0-rc.5-macos-arm64.zip`. More detail:
[Opening a downloaded release app](../SheepStation/README.md#opening-a-downloaded-release-app-gatekeeper).

## Known issues

| What you see | What to do |
|---|---|
| The Mac OS installer stops partway through copying with **"Problems were encountered reading the source file"** (about 3 in 100 test installs). | Quit the installer and run **Install** again. |
| **Startup takes longer after a Force Stop or crash**, because Mac OS checks the disk (56–133 seconds in testing). | Let the disk check finish. |
| **Some QuickTime movies play without sound**: those with older compressed audio (`QDM2`), such as Apple's "Sample Movie". | Uncompressed QuickTime sound and Panic Audion AIFF/MP3 playback work. |
| **Panic Audion 3.0.2 Classic** can crash if you encode an MP3 and then open a file in the same session (an Audion bug; happens on QEMU too). | Quit and reopen Audion between encoding and opening or playing tracks. |
| **A Mac occasionally quits early in startup** before Mac OS appears (intermittent `SIGTRAP` seen twice in launch testing, with no crash report). | Start the Mac again; it starts normally on retry. If it keeps happening, create a bug report. |
| macOS says the app "could not be verified" the first time you open it. | Follow [Opening the app the first time](#opening-the-app-the-first-time). Developer ID signing and Apple notarisation are deferred for pre-releases. |

Other limits:

- **OS 9.3 Beta 1 forward-only upgrades and Spare Mac isolation.** Upgrading to SheepStation OS 9.3 Beta 1 is forward-only from Mac OS 9.2.2; removed optional apps cannot be reinstalled from the Beta 1 Upgrade Disc once OS 9.3 is recorded (use **Clone & Upgrade to OS 9.3…** or **Duplicate** first to keep a separate 9.2.2 copy). A disposable **Spare Mac** turns off camera, microphone, networking, redirects, clipboard, shared folders, seamless mode, and automation, and is not a security sandbox.
- **Hybrid Applications and Host Web Service are not ready for general use.** **SheepStation →
  Settings…** has a section for each. They are unfinished groundwork for future Mac OS 9 apps, RC5
  includes no apps that use them, and both are off by default. Leave them off. While **Hybrid
  Applications** is on, SheepStation can refuse to save a snapshot or suspend a Mac; to undo that,
  turn it off, shut down the Mac and start it again. Progress is tracked in
  [#278](https://github.com/khawkins98/SheepStation/issues/278).
- **UnClassic limits.** Requires an installed Mac OS 9.2.2 Mac with Coherent Memory, automatic
  `v02.28` ROM, and at least 128 MB RAM. One UnClassic Mac runs at a time, whole-machine snapshots
  and Hibernate stay off while UnClassic is enabled, right-click uses **Control-click**, and while
  UnClassic holds the second disk slot, live CD/Guest Tools inserts require shutting down first.
- **Virtual PC 6.1 scope.** G4 little-endian mode is verified booting FreeDOS 1.2 to the DOS prompt
  in Virtual PC 6.1; Windows 98/XP is not verified yet.
- **Internet (NAT)**, the default, works without extra software but cannot carry AppleTalk or
  accept incoming connections.
- **VDE networking** needs a running switch at the configured endpoint; Homebrew's `vde` package
  provides `vde_switch` if you want to run your own ([networking FAQ](FAQ.md#does-networking-work)).
- **Display & 3D.** **SheepStation Display** is the default adapter (accelerated 2D QuickDraw,
  **Follow Window Size**, and experimental opt-in **Hosted OpenGL Preview** on Metal, which pauses
  live snapshots while enabled). **Known Hosted OpenGL Preview limitation:** `glReadPixels` is not
  currently dispatched on Hosted OpenGL, so RGBA and BGRA `glReadPixels` calls leave the caller's
  destination buffer unchanged (6 accepted pilot differences in
  [`catalogue.json`](../SheepShaver/tools/api-compat/catalogue.json)); no affected commercial
  applications are confirmed beyond `ApiCompatGLProbe` yet, and affected titles should be recorded
  before proposing an implementation. Deprecated **ATI Rage 128 Pro** 3D rendering is experimental and
  varies by title, and its **Follow Window Size** mode uses the modes Mac OS's ATI driver offers;
  for unaccelerated 2D compatibility choose **Standard Display**. The experimental deprecated **ATI
  Radeon R100** option is 2D only and fixed at 640×480
  ([details](../SheepStation/README.md#graphics-adapters-and-input)).
- **iMovie preview colors on ATI Rage 128 Pro.** Bright colors in the iMovie 2.0.1 preview pane are
  4 to 9% darker in Millions of colors, and 3 to 6% in Thousands, than on **Standard Display**. Which one matches a real card is not
  known. The exported video and audio are identical
  ([#275](https://github.com/khawkins98/SheepStation/issues/275)).

### Reported, not yet tested

Coverage boundaries that remain unverified or untested across setups:

- **Intermittent early-startup `SIGTRAP` (exit `133`):** Observed twice in launch testing with no
  matching crash report (retrying reached Finder).
- **Pasted Save filename ignored once:** Reported once (the file saved under a content-derived
  name); cause unresolved.
- **Clean Mac upgrades and browser downloads (partly tested).** On a clean virtual Mac, RC5 passed
  the download, install and RC4 update rows (`C1`, `C2`, `U1`, `U2`) of
  [`RELEASE-CLEAN-MAC-TEST.md`](dev/RELEASE-CLEAN-MAC-TEST.md). Rows `Q1`, `S1` and `G1`, and a second
  physical Mac, remain `UNMEASURED` for RC5.
- **Localized / non-universal Mac OS 9 installers:** Accepted for installation, but untested for the
  "Updating Apple hard disk drivers" 10-second pause patch (US 9.0.4/9.1/9.2.1 match by code
  inspection only; if a localized installer pauses past one minute, uncheck **Update Apple Hard Disk
  Drivers** under **Options…**).
- **Physical PowerPC Mac OS 9.2.2 API compatibility references (`UNMEASURED`):** Reference captures from real PowerPC Mac hardware for the 5-probe guest API compatibility suite remain `UNMEASURED` for RC4 by maintainer decision. Guest-fallback vs. accelerated SheepStation routes are verified, and the capture guide and dry-run rehearsal merged in [#282](https://github.com/khawkins98/SheepStation/pull/282); synthetic fixtures do not certify physical hardware parity. Tracked post-RC4 in [#290](https://github.com/khawkins98/SheepStation/issues/290).
- **VDE, AppleTalk, 3D titles & older Mac OS pairings:** VDE bridged networking, AppleTalk bridging,
  Rage 128 Pro 3D rendering across games, and softly deprecated pairings (`7.5–9.0.4`, `9.2.1`,
  non-`v02.28` ROMs) are best-effort and unverified end-to-end.

## If something breaks

You can turn each feature off for one Mac in the app. Shut the Mac down first, and please tell us
if you needed to.

| To change or turn off | In the app |
|---|---|
| Virtual Memory | **Mac Settings → Mac Memory**, choose **Off** (or **On** / **Follow Mac OS**) |
| Networking (the Ethernet card) | **Mac Settings → Networking**, choose **None** |
| Graphics adapter (Follow Window Size, SheepStation Display, or deprecated ATI) | **Mac Settings → Display**: turn **Follow Window Size** off, or choose **Standard Display** |
| 16-bit USB mouse axes | **Mac Settings → Mouse & Keyboard**, set **USB Mouse Movement** to **8-bit (compatibility)** (shut down first; match the saved width when resuming a snapshot) |
| Automation (MCP) | **Mac Settings → Automation (MCP)**, toggle **Allow automation (MCP)** off (or revoke clients in **SheepStation → Settings… → Automation (MCP)**) |
| Hybrid Applications or Host Web Service (not ready for general use) | **SheepStation → Settings…**, clear **Enable Hybrid Applications** or **Enable Host Web Service** (applies the next time a Mac starts) |
| Secure websites (SheepSSL) | **Mac Settings → Networking**, set **SheepSSL** to **Off** |
| Simplified secure pages | **Mac Settings → Networking**, set **Simplify modern web pages** to **Off** |
| UnClassic (Linux apps) | **Mac Settings → UnClassic**, toggle **Enable UnClassic on this Mac** off |
| Disk DMA transfers | **Mac Settings → Advanced → Storage bus**, choose **PIO: Compatibility** |
| Remembered PRAM settings | **Mac Settings → PRAM**, set **Remember PRAM settings** to **Off** |

## Reporting a problem

Choose **Help → Create Bug Report…** in the app (or **Create Bug Report…** / **Copy Summary** in
a Mac's **Actions** menu). Create Bug Report collects screenshots and logs into a zip file, while
**Copy Summary** copies short system details for pasting into an issue. Open an issue at
[SheepStation issues on GitHub](https://github.com/khawkins98/SheepStation/issues), attach the zip,
and say which Mac and macOS version you used and what you were doing when it went wrong. Before
attaching it, open the zip and check it for anything personal: SheepStation masks common personal
details, but not everything
([what it collects](../SheepShaver/docs/USER-HANDBOOK.md#bug-reports-and-personal-information)).
More answers are in the [FAQ](FAQ.md) (also offline via **Help → SheepStation Help**), and bundled
open-source notices are under **Help → Third-Party Acknowledgements…**.

## Details for developers

**Build & packaging.** Release packaging pins `MACOSX_DEPLOYMENT_TARGET=26.2` and rejects any
bundled Mach-O with a newer `minos`
([details](../SheepStation/DEVELOPMENT.md#packaging-licences-and-limits)).

**Switches for source builds.** Each turns off one change at a time; note where each must be set.

| To turn off | Setting | Where to set it |
|---|---|---|
| Guest Virtual Memory | `NS_M18_GUEST_VM_OFF=1` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_M18_GUEST_VM_OFF=1` |
| Ethernet card on 9.2.2 | `NS_NW_GMAC=0` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_NW_GMAC=0` |
| ATI picture following the Mac's resolution | `NS_ATI_HOST_FOLLOW_GUEST=0` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_ATI_HOST_FOLLOW_GUEST=0` |
| ATI 2D drawing at more resolutions and depths | `NS_ATI_2D_GENERAL=0` | `sheep boot --profile newworld-native-product-v0228 --optical <installer.iso> --env NS_ATI_2D_GENERAL=0` |
| Pre-formatted Fresh Install disk (creates a blank disk instead) | `NS_PREFORMAT_SYSTEM_DISK=0` | In the environment that **creates** the disk: the environment the app runs in, or `sheep media create --preformat-from`. It has no effect on `sheep boot`. |

[^spread-boot]: On Apple M5, SheepStation reached Finder in 13.1, 13.3 and 14.2 s in the earlier RC2 study. QEMU 11.0.2 took 30.2–31.0 s (median 30.8 s). In a separate quiet session, [Ptolemy 1.0](BENCHMARKS.md#ptolemy-10-benchmarks) reached Finder in 26.09 s at the median of three boots.
[^spread-apps]: Apple M5 run-to-run ranges: CINEBENCH 2003 1-CPU `347–353 CB-CPU` (2-run mean `350.0`, wall `78.83 s`, `a8a2f4ea`); MacBench 5.0 `#15 Phase 4` Graphics `32,015` / Processor `9,494` / Disk `24,378` / CD-ROM `63,882`; Photoshop 7.0.1 Unsharp Mask `2.12 s` wall (`1.72 s` CPU); iTunes 2.0.4 MP3 encode `3.07–3.20 s` wall (`1.33–1.41 s` CPU); AltiVec Fractal Carbon `1.0 s` (`13,499 MFlops`, paired load spread `6,302.8–7,535.4 MFlops`; [`BENCHMARKS.md`](BENCHMARKS.md)).
[^spread-vm]: Guest Virtual Memory adds ~`11%` host CPU instructions ([ARCHITECTURE.md](ARCHITECTURE.md#system-architecture-coherent-memory-default-and-new-classic-experimental) / [BENCHMARKS.md](BENCHMARKS.md)), measured across controlled VM-on vs. VM-off arms on Mac OS 9.2.2 (`v02.28`).
