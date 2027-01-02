# SheepStation changelog

Full development history: private archive `khawkins98/NewSheep` (access on request).

This public changelog lists releases only. SheepStation (earlier alphas were called
SiliconSheep) runs universal Mac OS 9.2.2 on Apple silicon Macs, using SheepShaver with an
AArch64 JIT. The alphas below were private pre-releases for invited testers.

## Unreleased

- **Every eligible Mac has its own PRAM.** A Mac OS 9.2.2 Mac that never had **Remember PRAM settings** gets it at its next start, without a question and without a change to its disks, and SheepStation tells you once in the Library window. Setting up OS 9.3 on such a Mac turns it on first. If SheepStation cannot make it, for example because the disk is almost full, the Mac starts as before and the next start tries again. An **Off** chosen in the New Mac assistant is now remembered, and copies of the Mac keep it. The text beside the choice says what Off means: Mac OS forgets PRAM settings at every restart, the clock can show 12:00 AM while the Mac sleeps, and SheepStation OS 9.3 cannot be installed.
- **Suspended states and snapshots saved without PRAM open again.** Turning on **Remember PRAM settings** made every older suspended state and snapshot of that Mac unusable, because the engine refuses a state that does not match. SheepStation now opens such a session the way it was saved.
- **Shut Down and Restart from the host work while Mac OS 9 sleeps.** A request that arrived during sleep, or in the 8 seconds after it, was lost: no dialog came and the Mac kept running. SheepStation now wakes the Mac first and asks when Mac OS listens again, about 10 seconds later. If you ask for Restart and then for Shut Down in that time, the last one counts.
- **Wait for a stable screen** ([#433](https://github.com/khawkins98/SheepStation/pull/433)). MCP clients can use `wait_for` with `frame_stable` to compare three samples of the display or a rectangle. Pass a previous capture signature as `since` to require a change first. This needs both Observe UI structure and Share screen content. Cropped captures now ask callers to retry if the guest cannot report its screen size.
- **MCP tool annotations, post-action views, typing progress, and parameter docs** ([#431](https://github.com/khawkins98/SheepStation/pull/431), [#433](https://github.com/khawkins98/SheepStation/pull/433)). Adds standard MCP `annotations` (`readOnlyHint`, `destructiveHint`, `idempotentHint`, `openWorldHint`) and per-argument schema descriptions across all MCP tools, an optional `then` (`"none"`, `"front_state"`, or `"screenshot"`) follow-up view on 11 action tools that checks `observe_ui`/`share_screen` consent up front, retries transient `front_state` foreground errors for up to 1 s (failing immediately if foreground snapshots are `disabled`), preserves primary action success if follow-up capture fails or is revoked, and filters invalid `then` values uniformly in audit logs, `chars_sent` / `total_chars` progress reporting on `type_text` (including post-loop `control_input` revocation), and pre-consent `agent-unarmed` checks across all Guest Agent tools (ideas credited to Sprout 0.5.7 in `CREDITS.md`; no code used).
- **Guest Tools 20 & MCP follow-ups** ([#425](https://github.com/khawkins98/SheepStation/issues/425)). Clamps outgoing Apple Event timeouts inside `SheepStation Agent` to the script's remaining deadline (and refuses new sends once stopped), guards `Get Classic Software` and `SheepStation-Apps` volume scans against dimmed ejected discs, and optimizes `agent_get_script_dictionary` to fetch only the Resource Manager header, map, and `'aete'`/`'scsz'` slices instead of the whole resource fork.
- **Guest Tools 19: ejected-disc fix for Install Certificate & Open Start Page** ([#392](https://github.com/khawkins98/SheepStation/issues/392)). Skips ejected discs still shown dimmed on the Desktop when searching for web browsers (`gt_is_ejected` in `gt_find_app`), preventing Mac OS from halting behind a `"Please insert the disk ..."` alert when **Install Certificate** or **Open Start Page** is run while an ejected disc is on the Desktop.
- **Guest Tools 18 & MCP AppleScript execution** ([#353](https://github.com/khawkins98/SheepStation/issues/353)). Adds `agent_run_script`, which compiles and runs AppleScript inside the Guest Agent (10 s default / 30 s max timeout, 16 KB script / 32 KB result limits). Uses a separate session-only permission, **Run AppleScript in Mac OS 9**, which turns off when the Mac stops, on **Stop Control**, or when physical input pauses automation, and is refused while a writable Shared Folder is mounted. Requires the updated Guest Agent from Guest Tools 18 (run **Setup Agent** to update).
- **MCP static script dictionary decoder** ([#353](https://github.com/khawkins98/SheepStation/issues/353)). Adds `agent_get_script_dictionary`, a pure-Rust decoder for classic `'aete'` and `'scsz'` scripting terminology resources on top of `agent_read` (`fork: "resource"`), reading an application's static AppleScript dictionary without launching it and flagging `'scsz'` `0x8000` (`kAESupportsDynamicTerminology`). Uses the existing **Read files in Mac OS 9** permission and works with Guest Tools 17 or later.
- **MCP tools work with a Mac you resumed or restored.** After **Resume**, or after going back to a snapshot, every tool answered "Snapshot restore is in progress" until the Mac was shut down. The engine reported the restore as still running after it had finished. A client that had used the Mac before it stopped still has to reconnect, and the error now says so.

## [v1.0.0-rc.5](https://github.com/khawkins98/SheepStation/releases/tag/v1.0.0-rc.5) (2026-12-31)

Summary for users: [`docs/RELEASE-NOTES.md`](docs/RELEASE-NOTES.md#whats-new-in-v100-rc5). Note: `v1.0.0-rc.5` includes zero new benchmark sweeps, and clean second-Mac download/upgrade testing remains `UNMEASURED`.

- **SheepStation OS 9.3 Beta 1 Upgrade Disc & Installer** ([#357](https://github.com/khawkins98/SheepStation/pull/357), [#370](https://github.com/khawkins98/SheepStation/pull/370), [#383](https://github.com/khawkins98/SheepStation/pull/383), [#385](https://github.com/khawkins98/SheepStation/pull/385), [#387](https://github.com/khawkins98/SheepStation/pull/387), [#388](https://github.com/khawkins98/SheepStation/pull/388), [#390](https://github.com/khawkins98/SheepStation/pull/390), [#391](https://github.com/khawkins98/SheepStation/pull/391), [#403](https://github.com/khawkins98/SheepStation/pull/403), [#407](https://github.com/khawkins98/SheepStation/pull/407), [#412](https://github.com/khawkins98/SheepStation/pull/412), [#415](https://github.com/khawkins98/SheepStation/pull/415)). Bundles the release-pinned **SheepStation OS 9.3 Beta 1 Upgrade Disc** (`SheepStation 9.3` volume, `sheepstation-upgrade-disc/1` forward-only catalog), verified against its release-pinned SHA-256 digest before modifying a Mac's disk with zero private signing keys or online downloads. Adds a custom C2 `"SheepStation 9.3"` CD volume icon, a tightly cropped centered `384x320` C2 `StartupScreen` boot splash card (`'PICT'` ID 0, refusing to overwrite any existing custom `System Folder:StartupScreen`), a clean-room **About SheepStation OS 9.3** item in the Apple menu (explaining that unmodified Mac OS 9.2.2 `System`/`Finder` files keep *About This Computer* and *Apple System Profiler* reporting 9.2.2 for compatibility), and two seamless tiling desktop wallpapers (`SheepStation 9.3` purple default tile applied automatically when the stock Mac OS 9.2.2 background is untouched, matching dynamic `'coln'` resource IDs in `Mac OS Preferences`, plus `SheepStation 9.3 Classic` periwinkle tile). Adds the Classic Mac OS 5-step Upgrade Installer wizard (`Welcome`, `Read Me`, `Select Packages`, `Install`, `Done`) installing `OS 9.3 Core`, optional native Rust `SheepBatchImage` (`org.sheepstation.sheepbatchimage` v1.0.0) into `Applications (Mac OS 9)`, and optional **Stage Guest Tools 17 Disc on Next Boot**, backed by crash-recoverable SheepPkg v2 install journaling and a persistent trust store (`sheepstation-sheeppkg-trust/1`) enforcing monotonic rollback epoch and key custody/revocation checks. Ensures copies, Spare Macs, and restores of OS 9.3 Macs start cleanly ([#403](https://github.com/khawkins98/SheepStation/pull/403)), shows an **OS 9.3 Beta 1 Upgrade Ready** hint with shutdown guidance in the running Library detail pane, and refreshes upgrade eligibility automatically when a Mac starts, stops, or changes snapshots ([#407](https://github.com/khawkins98/SheepStation/pull/407)).
- **Per-Mac capability profile, 3-tier New Mac wizard, Spare Mac, & Clone & Upgrade** ([#350](https://github.com/khawkins98/SheepStation/pull/350), [#358](https://github.com/khawkins98/SheepStation/pull/358), [#369](https://github.com/khawkins98/SheepStation/pull/369), [#374](https://github.com/khawkins98/SheepStation/pull/374), [#382](https://github.com/khawkins98/SheepStation/pull/382), [#383](https://github.com/khawkins98/SheepStation/pull/383), [#406](https://github.com/khawkins98/SheepStation/pull/406), [#408](https://github.com/khawkins98/SheepStation/pull/408)). Adds a persisted per-Mac `machine_capability` profile (`faithful` default vs `enhanced`) resolved once at launch with fail-closed snapshot compatibility and host-grant isolation (Hybrid, WebView, UnClassic, MCP, and Shared Folders remain separately opt-in and off by default). Updates the New Mac setup wizard to three Mac experience tiers (**SheepStation OS 9.3 (Recommended)**, **Classic Mac OS 9.2.2 (Faithful / RC4 experience)**, and **Older Classic Mac OS 8.6 / 9.0 (Legacy / Advanced)**, alongside the optional UnClassic Linux apps step on Mac OS 9.2.2), clarifies on Step 2 that OS 9.3 starts from a Mac OS 9.2.2 installer disc or imported 9.2.2 system disk ([#406](https://github.com/khawkins98/SheepStation/pull/406)), and automatically confirms installation when switching **Control Panels -> Startup Disk** to the standalone target hard disk boots Mac OS 9.2.2 cleanly to Finder ([#408](https://github.com/khawkins98/SheepStation/pull/408)). Adds cold-boot disposable **Spare Mac** (`New Spare Mac…`, disabling camera, microphone, networking, redirects, clipboard, shared folders, seamless mode, and automation with change-tracked **Discard Spare Mac…** confirmation), and adds **Clone & Upgrade to OS 9.3…** to copy a Faithful Mac OS 9.2.2 Mac into an Enhanced Mac and open the Upgrade Installer.
- **Window & setup UX polish** ([#410](https://github.com/khawkins98/SheepStation/pull/410)). Removes the accidental Seamless Mode button from the SDL3 Mac window toolbar while keeping **View -> Seamless Mode** in the macOS menu bar and the exit status-bar dot.
- **Guest Tools 17 & MCP automation improvements** ([#343](https://github.com/khawkins98/SheepStation/issues/343), [#355](https://github.com/khawkins98/SheepStation/pull/355), [#359](https://github.com/khawkins98/SheepStation/pull/359), [#371](https://github.com/khawkins98/SheepStation/pull/371), [#376](https://github.com/khawkins98/SheepStation/pull/376), [#381](https://github.com/khawkins98/SheepStation/pull/381), [#386](https://github.com/khawkins98/SheepStation/pull/386), [#389](https://github.com/khawkins98/SheepStation/pull/389)):
  - **MCP menu selection and verified actions** ([#355](https://github.com/khawkins98/SheepStation/pull/355), [#371](https://github.com/khawkins98/SheepStation/pull/371), [#386](https://github.com/khawkins98/SheepStation/pull/386)). `held_menu_select` refuses submenus, separators, and duplicate names before touching the mouse, measures the drawn menu instead of estimating row positions, works on the first opening of a submenu over a window, returns to the menu title when a drag is interrupted (by an error, Stop, Pause, revoked permission, or physical input) instead of releasing over another item, works for **Help**, Apple menu items, and background activity, and replies `gesture: "sent"` and `effect: "unverified"` by default. Adds `submenu_item_title`, `select_popup`, `click_control`, `wait_for`, and `verify` (requiring **Observe UI structure**), reports `snapshot-timeout` instead of stale session errors when Mac OS is busy, lists up to 255 controls with `itemsIncomplete` (refusing named control/pop-up clicks when incomplete), allows 3 seconds to draw a menu, and omits UI text and control/window/choice/submenu names from replies and logs.
  - **Opened apps and documents come to the front** ([#386](https://github.com/khawkins98/SheepStation/pull/386)). `agent_open` documents how to open a disk, folder, document, or app by path, and the Guest Agent on Guest Tools 17 now brings opened apps and documents in front of the Finder (run **Setup Agent** from Guest Tools 17 to update).
  - **Smaller MCP screenshots and UI snapshots** ([#355](https://github.com/khawkins98/SheepStation/pull/355)). `capture_frame` accepts `max_width` and `since` (returning a `signature` in every capture reply), `ui_snapshot` accepts `scope: "front_window"`, UI snapshots recognise untitled or captioned Mac OS 9.2.2 pop-up menus (such as Finder Get Info), and the MCP audit log omits arguments that could hold scripts or file content.
  - **Fewer MCP tools and stricter permission enforcement** ([#359](https://github.com/khawkins98/SheepStation/pull/359), [#376](https://github.com/khawkins98/SheepStation/pull/376), [#381](https://github.com/khawkins98/SheepStation/pull/381)). Consolidated four redundant tools (`capture_region` into `capture_frame` with `x`/`y`/`width`/`height`; `volume_list` into `get_vm_status` with `include: ["volumes"]`; `extfs_list_roots` into `get_vm_status` with `include: ["shared_folders"]`; `input_button` into `input_pointer` with `button` and `down`), enforced per-capability permissions across every public MCP tool except `list_macs`, and added an on-demand 9.2.2 guest MCP runner (`SheepStation/tools/mcp_guest.py` / `make mcp-guest`).
  - **MCP can tell that the Guest Agent is out of date** ([#353](https://github.com/khawkins98/SheepStation/issues/353)). `get_vm_status` accepts `include: ["guest_agent"]`, which says whether the Guest Agent is running and whether to update Guest Tools. Older agents keep working for `open`, `quit`, `activate` and the Finder window list.
  - **MCP can read files in Mac OS 9** ([#353](https://github.com/khawkins98/SheepStation/issues/353)). The new tool `agent_read` lists folders and reads files on the Mac's own disks, with both forks, type and creator. It has its own permission, **Read files in Mac OS 9**, which lasts until the Mac stops or you click **Stop Control**. Shared Folders and file servers are refused, and nothing is ever changed. It needs the Guest Agent from Guest Tools 17.
  - **MCP permissions for one session are listed.** **SheepStation → Settings… → Automation (MCP)** now also shows what you allowed with **Allow This Session**, and you can revoke it there.
  - **MCP menu fixes from real use** ([#343](https://github.com/khawkins98/SheepStation/issues/343)).
    - `held_menu_select` no longer refuses items that only look disabled, such as **File > Save** in SimpleText after typing. It opens the menu, checks the item again, and closes the menu without choosing if the item is disabled or has moved.
    - `held_menu_select` accepts `Application` as the name of the menu at the right of the menu bar, so MCP can switch programs without the Guest Agent.
    - Three dots now match the ellipsis character in the names of menus, menu items, controls and windows. If two items differ only in that, both are refused.
    - `ui_snapshot` marks menu items that share a command key with `cmdKeyAmbiguous`, and its description now explains `plain` and `foreground`.
- **Engine & Core99 lab updates** ([#352](https://github.com/khawkins98/SheepStation/pull/352), [#356](https://github.com/khawkins98/SheepStation/pull/356), [#368](https://github.com/khawkins98/SheepStation/pull/368)). Delivers NK interrupts via physical `SPRG3` table lookups through shared checked physical reads and prevents JIT livelock on unresolved `live_dec` while keeping the `DEC` latch intact ([#352](https://github.com/khawkins98/SheepStation/pull/352)); adds gated single-CPU Core99 G4 topology (`NS_EXPERIMENTAL_CORE99_G4=1`, default off, double-gated under NewWorld `enhanced` capability) with UniNorth/KeyLargo GPIO MMIO and fail-closed snapshot refusals ([#368](https://github.com/khawkins98/SheepStation/pull/368)); and adds experimental opt-in MPC7400 TAU thermal polling (`#323`, [#356](https://github.com/khawkins98/SheepStation/pull/356)).

## [v1.0.0-rc.4](https://github.com/khawkins98/SheepStation/releases/tag/v1.0.0-rc.4) (2026-12-30)

Summary for users: [`docs/RELEASE-NOTES.md`](docs/RELEASE-NOTES.md#whats-new-in-v100-rc4).

- **Release hardening.** **Force Stop** kills an emulator that has not exited after 15 seconds. A running Mac survives a SheepStation crash. An interrupted disk mount is recovered or cleared the next time the disk is used, and stays quarantined when ownership is uncertain. MCP **Pause** and **Stop Control** survive a client reconnect. Release packaging places the Hybrid worker sandbox profile in helper `Resources`, and setup wizard / resize-sweep regressions are resolved ([#342](https://github.com/khawkins98/SheepStation/pull/342), [#348](https://github.com/khawkins98/SheepStation/pull/348)). A slowdown in the 68k emulator's own loops, introduced during RC4 development and never released, is fixed: copying the Mac OS 9.2.2 System Folder in the Finder no longer takes about four times as long.
- **Hybrid Applications and Host Web Service groundwork** ([#280](https://github.com/khawkins98/SheepStation/pull/280), [#287](https://github.com/khawkins98/SheepStation/pull/287), [#292](https://github.com/khawkins98/SheepStation/pull/292), [#293](https://github.com/khawkins98/SheepStation/pull/293)). **SheepStation → Settings…** has a section for each. Both are off by default and not ready for general use, and this release includes no apps that use them. Progress is tracked in [#278](https://github.com/khawkins98/SheepStation/issues/278).
- **16-bit QuickDraw on SheepStation Display** ([#313](https://github.com/khawkins98/SheepStation/pull/313)). Accelerated solid `FillRect` and same-depth `srcCopy` `BitBlt` in Thousands of colors (16-bit) on SheepStation Display, matching Millions (`NS_SHEEPSTATION_DISPLAY_ACCEL_16BIT=0` restores guest fallback in source builds).
- **Midpoint JIT far-link veneers** ([#300](https://github.com/khawkins98/SheepStation/pull/300)). Compiled PowerPC blocks more than 128 MiB apart now link directly through midpoint veneers instead of returning to the C dispatcher (`NS_JIT_CHAIN_VENEER=0` restores the previous path in source builds).
- **Startup Resolution, Screenshots and Bug Report Summary** ([#304](https://github.com/khawkins98/SheepStation/pull/304), [#305](https://github.com/khawkins98/SheepStation/pull/305), [#308](https://github.com/khawkins98/SheepStation/pull/308)). SheepStation Display and Standard Display open Mac OS 9.2.2 at the size set in **Mac Settings → Display**; **Screenshot** saves full pictures in **Pictures → SheepStation Screenshots**; **Copy Summary** in the Mac's **Actions** menu and launch-recovery banner copies troubleshooting details alongside **Create Bug Report…**.
- **Safer copies, restores and resumes** ([#307](https://github.com/khawkins98/SheepStation/pull/307)). **Duplicate** creates an independent Work Disk for the copy, restoring a snapshot or resuming after disk changes asks for confirmation first, and a Mac with a data disc in its drive boots from its own system disk.
- **Display brightness** ([#314](https://github.com/khawkins98/SheepStation/issues/314)). Standard Display and SheepStation Display now show the same colors as the ATI Rage 128 Pro adapter at every color depth, with the default Mac OS gamma. Standard Display was too bright, SheepStation Display was too bright below Millions of colors, 256 colors and fewer had Mac OS gamma applied twice, and black was shown as dark gray on Standard Display. Standard Display will look darker than before. Resuming a saved session on an ATI adapter no longer leaves the window black.
- **Floppy disks.** A Mac with no floppy configured no longer opens the removable disks and attached disk images between 800 KB and 1440 KB that it finds on the host at startup, which could stop macOS from ejecting them. A USB floppy drive is no longer picked up automatically.
- **Guest Tools 15 fixes.** SheepStation Dock opens at the bottom center of the screen, its button menus stay open after a click and no longer ask for missing discs, and its **Dock** menu uses submenus. It quits when Mac OS asks, so **Shut Down** and **Restart** work while it is open. **Set Time Zone** reports when the Mac did not keep the setting. On a Mac with no saved city it also stores the time zone's reference city, which stops the "time zone is not valid" warning in zones such as Berlin, Paris and New York. Others, such as Auckland and Adelaide, still show it until you choose a city once in **Date & Time**.
- **USB mouse** ([#272](https://github.com/khawkins98/SheepStation/pull/272)). Fast mouse movement reaches Mac OS in one 16-bit report. **USB Mouse Movement** in **Mac Settings → Mouse & Keyboard** restores 8-bit reports, which a session saved by RC3 or earlier needs before it can resume.
- **iMovie on ATI Rage 128 Pro** ([#275](https://github.com/khawkins98/SheepStation/issues/275)). iMovie 2.0.1 no longer overwrites system memory and stops when it opens a project on the deprecated ATI adapter. The preview pane, which stayed black, now shows the video in Thousands and Millions of colors.
- **Guest-timed pointer gestures** ([#269](https://github.com/khawkins98/SheepStation/pull/269)). Added the MCP tool `input_gesture`, under the existing **Control keyboard and mouse** permission. Physical input, disconnecting or restarting cancels a gesture.
- **Hosted OpenGL Preview** ([#248](https://github.com/khawkins98/SheepStation/pull/248)). Added compiled vertex arrays and faster vertex reads. The preview remains opt-in; `NS_OPENGL_SPIKE_CVA=0` restores the previous path in source builds.
- **Input state** ([#207](https://github.com/khawkins98/SheepStation/pull/207)). Losing window focus releases held keys and mouse buttons, and Restart clears leftover input state.
- **Round 3 ARM64 JIT optimizations** ([#196](https://github.com/khawkins98/SheepStation/pull/196), [#204](https://github.com/khawkins98/SheepStation/pull/204), [#206](https://github.com/khawkins98/SheepStation/pull/206)). Added compiled handling of `lmw`/`stmw` across a page boundary, comparison results kept in host flags through memory loops, and same-page extended basic blocks. All are on by default. See the [Round 3 benchmarks](docs/BENCHMARKS.md#december-26-round-3-polish-and-cumulative-quiet-host-ab).
- **UnClassic supervision** ([#201](https://github.com/khawkins98/SheepStation/pull/201)). A watchdog shuts down the Linux system if its supervisor exits, and a warm Restart resets per-boot hardware state.
- **Automation control** ([#189](https://github.com/khawkins98/SheepStation/pull/189), [#199](https://github.com/khawkins98/SheepStation/pull/199)). Client disconnects stop typing and cancel pending approvals and clicks. Audit log exports ask where to save.
- **Network and graphics limits** ([#198](https://github.com/khawkins98/SheepStation/pull/198)). Port forwards listen on host loopback only. Guest graphics batches and texture storage are bounded.
- **Launch settings** ([#190](https://github.com/khawkins98/SheepStation/pull/190)). The app accepts only supported diagnostic environment settings when it starts a Mac.
- **Disks, Shared Folders and snapshots** ([#184](https://github.com/khawkins98/SheepStation/pull/184), [#185](https://github.com/khawkins98/SheepStation/pull/185), [#186](https://github.com/khawkins98/SheepStation/pull/186)). Disk transfers stop at the image and partition boundaries. Shared Folder names containing `/` round-trip. Snapshot capture fails if PRAM cannot be saved.
- **Round 2 ARM64 JIT optimizations** ([#192](https://github.com/khawkins98/SheepStation/pull/192)). The JIT now keeps more values in registers across loop iterations, handles signed halfword loads with address updates directly, and removes redundant byte swaps from eligible memory copies. See the [Round 2 benchmarks](docs/BENCHMARKS.md#december-25-round-2-jit-optimizations).
- **Shared Folders catalog safety** ([#183](https://github.com/khawkins98/SheepStation/pull/183)). Kept live ExtFS catalog IDs intact after failed leaf file/directory creates.
- **Core workspace extraction** ([#175](https://github.com/khawkins98/SheepStation/pull/175), [#177](https://github.com/khawkins98/SheepStation/pull/177), [#180](https://github.com/khawkins98/SheepStation/pull/180), [#181](https://github.com/khawkins98/SheepStation/pull/181)). Moved VM services, disk operations, boot lifecycle helpers, UnClassic settings, and MCP tools out of the Tauri shell into a shared, Tauri-free Rust workspace (`SheepStation/core`).
- **Guest, MCP and tooling hardening** ([#178](https://github.com/khawkins98/SheepStation/pull/178)). Added bounds and error checks across the emulator engine, desktop app, MCP bridge (untrusted-content marking, path redaction, pre-auth connection limits), and tooling.
- **Session resume, Work Disks, Shared Folders and Seamless outlines** ([#174](https://github.com/khawkins98/SheepStation/pull/174), [#176](https://github.com/khawkins98/SheepStation/pull/176)). Verified saved sessions before consuming them, restored Work Disks and Shared Folder delete authority cleanly across resume, and preserved seamless drag and resize outlines through release.
- **Engine VNC removal and RC4 UI polish** ([#173](https://github.com/khawkins98/SheepStation/pull/173)). Removed the retired engine-side VNC server completely and polished Settings, Snapshots, Setup Wizard, and MCP consent dialogs.
- **RC4 architecture cleanup, native Rust launcher and Automation (MCP)** ([#168](https://github.com/khawkins98/SheepStation/pull/168)). Retired the ~39 MB bundled CPython runtime and shell wrapper scripts in favor of a native Rust launcher with kernel `flock` custody and native HFS+/APM/ATA helpers; pruned ~65k lines of dead legacy platform code (`dyngen`, x86, MIPS, Windows, X11, GTK, SDL1/2); added the opt-in local Automation (MCP) server with per-capability consent, audit logging, and Guest Tools 15's optional **SheepStation Agent**.
- **Round 1 AArch64 JIT optimizations** ([#167](https://github.com/khawkins98/SheepStation/pull/167)). Enabled seven Doom-inspired AArch64 JIT instruction-count optimizations by default, including out-of-line cold-tail splitting for coalesced memory spans, self-loop CR sinking, fused 32-bit immediates, and `mulli` strength reduction.
- **Credits and sound** ([#166](https://github.com/khawkins98/SheepStation/pull/166)). Put all project attributions into one [`CREDITS.md`](CREDITS.md) shown in **Help → Third-Party Acknowledgements…**, and updated Mac OS 9 audio device reporting so it shows one speaker without silent dummy inputs (optional microphone input is unchanged).

## [v1.0.0-rc.3](https://github.com/khawkins98/SheepStation/releases/tag/v1.0.0-rc.3) (2026-12-21)

Summary for users: [`docs/RELEASE-NOTES.md`](docs/RELEASE-NOTES.md#whats-new-in-v100-rc3).

- **Recommended applications** can download a verified Sheep Apps disc after installation when a trusted channel is configured. On an existing Mac, open **Software Library → Apps & Utilities → Sheep Apps**, or follow the Sheep Apps link in Help. Local discs can be selected in setup or Guest Services.
- **Guest Services** clears temporary discs when a Mac stops, so the Library no longer reports a missing disc.
- **Work Disk** can attach while a newly imported Mac OS 9.2.2 system is running.
- **SheepStation Display** matches the previous default desktop tones in 32-bit color mode.
- **Setup and resume.** The Library identifies the startup installer disc, and the import assistant explains how to recover from ambiguous or locked system partitions. Installer-boot snapshots restore the system disk in its original slot.
- **Hosted OpenGL Preview.** Macs using a separate ROM file get startup-partition guidance in Display and Guest Tools before making changes inside Mac OS.
- **Virtual Memory** ([#153](https://github.com/khawkins98/SheepStation/pull/153)). Games and apps can resume compiled PowerPC code after calling host services. This speeds up Quake III Arena with Hosted OpenGL Preview and Virtual Memory on.
- **SheepStation Display** ([#151](https://github.com/khawkins98/SheepStation/pull/151)). New Macs get accelerated 2D QuickDraw by default. Guest Tools 13 offers Hosted OpenGL Preview as an option.
- **iMovie export** ([#152](https://github.com/khawkins98/SheepStation/pull/152)). The JIT adapts to changes in floating-point mode, reducing repeated calls to the interpreter.
- **Display** ([#141](https://github.com/khawkins98/SheepStation/pull/141)). The whole desktop stays visible when you shrink the SDL3 window.
- **Shared folders** ([#142](https://github.com/khawkins98/SheepStation/pull/142)). With MacJapanese selected on macOS, lookups distinguish names that previously collided. Shortened names keep double-byte characters intact.
- **Exchange Disk** ([#143](https://github.com/khawkins98/SheepStation/pull/143)). Imports verify both forks and Finder type and creator before replacing the disk.
- **Guest Tools** ([#144](https://github.com/khawkins98/SheepStation/pull/144)). Release packaging verifies the tool in each slot and the setup wizard’s launch destinations. Incremental builds pick up icon edits. [Unchanged rebuilds](https://github.com/khawkins98/SheepStation/pull/145) no longer prompt for the same version again.
- **UnClassic** ([#146](https://github.com/khawkins98/SheepStation/pull/146)). Removal and repair preserve the old Linux runtime in a recovery folder. A fresh install does not automatically import those files.
- **Snapshots and resume** ([#148](https://github.com/khawkins98/SheepStation/pull/148), [#149](https://github.com/khawkins98/SheepStation/pull/149)). The engine reconnects shared folders, keyboard input and the saved display. Repeated restores reuse the open classic disk driver when it has no media attached.
- **PowerPC emulation** ([#150](https://github.com/khawkins98/SheepStation/pull/150)). The JIT now discards compiled code if a forward branch still lacks a destination. Three experimental speed optimizations are off by default.

## [v1.0.0-rc.2](https://github.com/khawkins98/SheepStation/releases/tag/v1.0.0-rc.2) (2026-12-18)

- **UnClassic.** Run Linux applications in Mac OS 9 windows with the optional ARM64 runtime.
- **Guest Tools 12.** Set up Direct Pointer and the optional SheepStation Dock. Review selected tools before running them.
- **Snapshots and Hibernate.** Save a running Mac, suspend it when closing the window, or hibernate from Finder. These features are unavailable while UnClassic is enabled.
- **Everyday use.** Improved printing, keyboard navigation and first-run setup.

### Compatibility

- **Data folders (`v1.0.0-rc.1` onward):** App data lives in
  `~/Library/Application Support/SheepStation` and the ROM cache in
  `~/Library/Caches/SheepStation/roms`. Earlier `SiliconSheep` alpha folders do not migrate
  automatically; move them by hand and leave compatibility symlinks (or rewrite paths in
  `VMs/vms.json` and per-Mac `prefs`) as described in `SheepStation/README.md`.
- **Shared Folder default (`#56` / `#38`):** `v1.0.0-rc.1` temporarily turned the Shared Folder
  default off (`#33`) because the single-owner `.Disk` collided with `.AppleCD` on unit 62. Post-rc.1
  builds move single-owner `.Disk` to a free unit, fall back to classic ExtFS when needed, and
  re-enable the default for eligible Macs.
- **Whole-machine snapshots & cross-build restore (`#50`, `#74`):** Snapshot bundles
  (`<bundle>/snapshots/<id>/`) use `manifest.json` `format_version: 1` and `state.bin` `SSVMST01`
  format version `1` (per-section TLV `schema_version: 1`). Since `#74`, `build_id` is retained
  as provenance rather than an exact-build gate (`require_exact_build_id = false`), so snapshots
  and `"Suspended"` Macs restore across compatible builds and updates whenever wire versions, ROM
  digest/version, profile, machine form factor, CPU PVR, RAM layout, network mode, and disk
  SHA-256 digests match (fail-closed on mismatch). `v1.0.0-rc.1` itself did not ship snapshots.
- **Persisted format versions:** `vms.json` uses `schema: 2` (one-way upgrade from legacy bare
  arrays, preserving original bytes in `.manifest-originals/`), native NVRAM uses `NSNVRAM1` v1
  (`NSNVI001` / `NSNVRC01` / `NSNVRAI1` / `NSNVRCM1` v1), full-state archive/restore uses
  `NSFSAR01`/`NSFSRS01` v1, the Software Update schedule receipt uses `schema: 2` (reads `1` and
  `2`), Guest Tools uses `sheepstation-guest-tools/1`, `.sheepstation` Mac pointer documents
  `sheepstation-mac-pointer/1`, the SheepPkg v2 trust store uses
  `sheepstation-sheeppkg-trust/1` with monotonic rollback epoch and explicit `revoked_key_ids`,
  and the unified forward-only Upgrade Disc catalog uses `sheepstation-upgrade-disc/1`. See
  [`docs/dev/PERSISTENT-FORMATS.md`](docs/dev/PERSISTENT-FORMATS.md).

## v1.0.0-rc.1 (2026-12-10)

The first public release and the release candidate for 1.0.

- **Faster on Apple silicon.** A broad JIT and device performance wave: most AltiVec vector and
  scalar floating-point instructions now compile to native ARM64, with lighter address
  translation, TLB and dispatch work. In the maintainer's head-to-head runs on an Apple M5
  against QEMU 11.0.2 (`mac99` G4, 256 MB, Virtual Memory on), Mac OS 9.2.2 starts in about half
  the time and workloads such as Photoshop 7.0.1, iTunes MP3 encoding, CINEBENCH 2003 and AltiVec
  Fractal Carbon run about 1.7 to 16 times faster, with identical output
  ([benchmarks](docs/BENCHMARKS.md)).
- **Faster disks.** New World hard disks and CDs use Multiword DMA by default, cutting clean-install
  copy time by about 15%; **Mac Settings → Advanced → Storage bus** chooses the transfer mode or
  turns DMA off. ATI Rage 128 Pro 2D drawing gains faster paths.
- **More installer discs work.** The MacOS9Lives "Unsupported G4s" disc (Mac OS ROM `10.2.1`) and
  9.2.2 discs carrying ROM `8.8.1` are admitted, CD images that end on a 512-byte boundary mount,
  and choosing a `.zip`, `.7z` or other archive instead of a disc image now asks you to extract it
  first. The universal 9.2.2 installer remains the tested, recommended image.
- **New Mac setup fixes.** Installer preflight works before the VM library exists,
  preserves storage-access failures, and distinguishes launcher failures from invalid
  media. The default fresh-install flow refuses older ROM families, and bundled
  launchers avoid optional Git queries that can block on protected checkout folders.

- **The app is now SheepStation.** It builds as `SheepStation.app`, and its windows, menus and
  help use the new name. App data moves to `~/Library/Application Support/SheepStation` and the
  ROM cache to `~/Library/Caches/SheepStation/roms`. Nothing migrates automatically: move an
  earlier alpha's `SiliconSheep` folders by hand (steps in `SheepStation/README.md`).
- **Native SDL3 Console (replaces noVNC).** Running Macs open in a native macOS
  `SheepStation Machine.app` helper window backed by SDL3/Metal with a compact native toolbar and
  menu bar, 4-way safe close confirmation, resize confirmation, drag-and-drop staging and Work Disk
  handover, and zero embedded WebView or VNC server overhead. The Tauri Library window stays the
  single supervisor for setup, settings, media, and diagnostics.
- **GPLv2-compatible release builds with zero OpenSSL.** Release bundles build `SheepShaver`
  without `libvncserver` or OpenSSL (`--without-vnc`), use statically linked LGPLv2.1+ GnuTLS for
  SheepSSL, isolate the JIT entitlement strictly to the `SheepStation Machine.app` helper via
  bottom-up signing, and verify the full dependency closure automatically during packaging.
- **SheepSSL secure web (on by default).** Navigator 4.77 and Internet Explorer 5 can open modern
  `https://` sites through a host-side bridge in Internet (NAT) networking using statically linked
  GnuTLS 3.8 and macOS system trust, with per-Mac **Automatic (default)**, **On**, and **Off**
  controls in **Mac Settings → Networking**.
- **SheepStation Guest Tools disc and Setup Guest Tools wizard.** **Insert Guest Tools** (from the
  Mac window's **Devices → Optical Drive** menu or toolbar, or **Mac Settings → CD/DVD**) mounts a
  component-based disc with a guided **Setup Guest Tools** wizard, **Install Certificate**,
  **Classic Web Starter**, **Set Time Zone**, **Network Check**, **Shared Folder Helper**, and
  **Guest System Report**, plus update indicators when newer tools ship.
- **Two-way clipboard with Unicode.** Text copies both ways between macOS and Mac OS 9.2.2, using
  Unicode in Unicode-aware apps and Mac Roman in classic apps (including Linux SDL3 clipboard
  support).
- **Window awareness and storage improvements.** The Mac window title mirrors the active Mac OS
  front application, **Mac Settings → Networking** adds an experimental paravirtual SheepStation
  Ethernet adapter alongside default Apple GMAC, and 9.2.2 Macs support attaching writable
  secondary disks.
- The app's source directory is now `SheepStation/`.
- Licensing cleanup before the public release: the app declares `GPL-2.0-or-later`, and
  `COPYRIGHT` carries the GPLv2 section 2(a) modification notice and the list of upstream changes
  ported.
- First public release of the source tree.

## v0.1.0-alpha.3 (2026-12-02)

Taken from the published alpha.3 release notes.

- **Virtual Memory follows Mac OS by default.** On universal Mac OS 9.2.2 (`v02.28`) with 128,
  256 or 512 MiB of RAM, **Follow Mac OS** lets Mac OS's own Memory control panel turn Virtual
  Memory on or off on Coherent Memory. Legacy Routed Memory is retired.
- **Restart works in the same window.** Special → Restart resets NewWorld Macs in place without
  relaunching the app process, keeping PRAM and the Startup Disk selection across restarts.
- **Mac Settings moves to its own window**, with unsupported legacy options hidden. The ATI Rage
  128 Pro Ps supports **Follow Window Size**, and the app helps keep scheduled weekly Software
  Update checks from stalling Shut Down.
- **Sound plays streaming audio.** Sound Manager buffer completion streaming plays uncompressed
  PCM streams such as AIFF and live MP3 decoding in Panic Audion 3.0.2 Classic, and uncompressed
  QuickTime PCM tracks. Compressed QuickTime audio is still silent.
- **More native AltiVec and scalar FP fixes.** Eighteen more AltiVec instructions translate
  natively to Apple silicon NEON, alongside 24 scalar PowerPC floating-point conformance fixes.
- **The Mac OS 9.2.2 installer driver step no longer stalls for good.** At "Updating Apple hard
  disk drivers", the installer now pauses for about 10 seconds and continues.
- **Exchange and Work Disk tools are bundled**, with `GPL-2.0-or-later` notices packaged, so
  supported flows do not depend on Homebrew tools.

## v0.1.0-alpha.2 (2026-11-01)

- **PRAM settings persist.** Each new Mac OS 9.2.2 Mac gets its own emulated NVRAM, so settings
  such as the highlight colour and time zone survive restarts. It can be switched off per Mac.
- **Networking.** The Mac has an Ethernet card with NAT and DHCP, enough to load plain HTTP
  websites in Internet Explorer 5.
- **Shorter setup.** The system disk arrives pre-formatted in the size you choose, and the
  installer starts straight from the CD without the blinking `?`.
- Waking from sleep no longer hangs the Mac, and the ATI graphics option draws correctly at more
  resolutions and colour depths.

## v0.1.0-alpha.1 (2026-10-25)

- First alpha: install universal Mac OS 9.2.2 from your own installer CD image and reach the
  Finder on an Apple silicon Mac. No ROM file is needed; the app reads the ROM from the
  installer.
- The JIT reuses already-compiled code after validating it, which keeps the code cache from
  filling during an install.
- The emulated CD drive moves data by DMA by default.
- A guest access to memory past the end of RAM no longer crashes the emulator.
