# UnClassic

UnClassic is a local Reverse Classic experiment. An application running inside Mac OS 9 presents interactive windows backed by a second, diskless ARM64 Linux VM. Both VMs run on the same Apple silicon Mac. All software in the classic guest shares access to the experimental bridge. Use disposable media and no secrets.

The [New Mac Setup Assistant](UNCLASSIC-SETUP.md) selects UnClassic by
default for fresh Mac OS 9.2.2 installations in the prepared development
kit. Existing Macs and ordinary builds without that kit stay unchanged.
The [standalone library](#browse-the-alpine-catalogue) and isolated trial
paths remain available for testing individual profiles.

## How a session fits together

In shared sessions and isolated trials, the Mac application owns its
Toolbox window and menus. The host chooses which channels exist before
boot. Each Linux graphics worker captures its own Sway output. The Mac
draws the received pixels in the window and acknowledges each complete
revision before the next one.

```text
Mac OS 9 apps <-> SheepStation bridge <-> private Unix sockets
                                                  |
                                        host supervisor
                                        /             \
                             S: host preferences     virtio serial
                                                         |
                                              offline Linux workers
```

The letters below name socket endpoints within one session. They are
separate from the [bridge operations](#design-and-trust-boundary) and
the trial request bytes. A slot identifies a service. Any Classic code
can use a provisioned slot.

| Slot | Owner and lifetime | Authority and storage |
| --- | --- | --- |
| W | Firefox manager, new generation per launch | Focus gates input. The browser profile lives in guest RAM. |
| C | Galculator manager, new generation per launch | Focus gates input. Calculator state is temporary. |
| M, A, G, R | Mousepad, AbiWord, Gnumeric and Ristretto in the combined desktop | Each launch owns a private temporary home, compositor and D-Bus session. |
| L, P | LibreOffice Writer and GNOME 2048 in the optional `--expanded` desktop | Enabled together when both are approved and `--expanded` is selected; same per-launch isolation. |
| N | Notes service in the three-app demo, one connection with logical reconnect | Only the active tag edits. The host checkpoints drafts and notes in plaintext. |
| T | Unprivileged shell, one attachment per boot outside the combined documents workspace | Temporary home. The host relays terminal bytes without logging commands. |
| D | Volume Sharing and Linux FUSE, one attachment in volumes or workspace mode | The Classic File Manager serves one selected volume to all Linux apps until sharing stops. |
| S | Software Center, one request per connection to the host | The host persists the featured selection and optional pending trial against an approved archive. No Linux port. |

**Terminal lifetime.** With `--documents workspace`, the Classic T slot
uses a private U socket to distinguish the managed protocol. Each of up to
12 launches gets a new PTY and home. Explicit Quit requests detach. The
next launch waits for the previous input and output to finish, all children
to be reaped, home removal and a matching end-of-session reply. An
ambiguous disconnect retires the service. This resets shell history and
home files only. The same Linux account can still see files it left in
`/tmp`, `/home/termapp` or the shared Mac volume. The Linux VM stays up.

**Shared session.** In [applications](../../SheepShaver/tools/unclassic/applications/),
`packages.py` selects the mode. `shared.py` creates the sockets and checks
that each Linux worker reports a distinct user and process on the same
boot. The separate Notes demo enters `shared.py` directly. Software Center
changes future launches through `store.py`. It cannot add a port to a
running session.

**Combined desktop.** After approving all four document apps, use
`linux_apps --documents workspace` (classic HFS volume `UDsk` tag `MAGR`,
profile `*MAGRTD`). Passing `--expanded` additionally enables LibreOffice
Writer (`L`) and GNOME 2048 (`P`, `UDsk` tag `MAGRLP`, profile `*MAGRLPTD`)
when both optional packages have been prepared and approved together
(`prepare libreoffice-writer gnome-2048`). Both modes select a persistent
Mac startup disk and one offline Linux VM while leaving the isolated trial
queue untouched.
[documents.py](../../SheepShaver/tools/unclassic/applications/documents.py)
maps fixed slots to the reviewed manifest. The same channel order drives
the boot profile and virtio endpoints. [combined.py](../../SheepShaver/tools/unclassic/applications/combined.py)
checks archive hashes and identical signed indexes, rejects conflicting
members, and caps the standard union at 320 APKs and 384 MiB of member
data (`512` APKs and `640 MiB` for `--expanded`, with a `384` APK / `448 MiB`
staging bound for Writer). Original archives supply icons and application
identities (`EXPANDED` uses built-in 6-color RGBA and monochrome icon
suites). Alpine resolves one signed offline desktop transaction (excluding
`!qt6-qtmultimedia-ffmpeg` strictly on `*LP*` where Writer and Ristretto/Tumbler
would otherwise cross-trigger that unstaged optional `install_if`, allocating
`6144M` QEMU RAM when `L` is present, and running `rm -rf /repo` once
verification finishes). Library managers (`M`, `A`, `G`, `R`, `L`, `P`)
isolate each worker's framed protocol on a private `$XDG_RUNTIME_DIR/uc.sock`
Unix stream socket so D-Bus activated services (such as AT-SPI `SpiRegistry`)
cannot inject stdout lines ahead of `LIBRARY <pid> <exe>`. A separately
approved shell can follow before users start. Per-app cached installation
layers have independent package databases and cannot be overlaid here.

For this profile only, the freshly generated Gallery requests a Finder
window for **Linux Applications**. The host resolves the root-level folder
by catalogue ID and sets the third Finder information word in both classic
HFS master directory blocks before wrapping the disk. See the traditional
open-window chain in [Apple TN1150](https://developer.apple.com/library/archive/technotes/tn/tn1150.html).
If the hint cannot be set or Finder ignores it, open the folder manually.
The startup disk is never a target of this preparation. Software Center
and the managed document editors (plus Writer in `--expanded`; 2048 omits
File sharing) can open **Volume Sharing** from their File menus. They activate
an existing chooser or launch the adjacent application.
They never forward a disk selection. The chooser uses the System Folder’s
volume to identify the startup disk. A distinct disk named Gallery holding
the chooser gets a temporary storage warning. These hints do not authorize
a grant. The user must select a writable volume and explicitly start sharing.

In this workspace, pressing Return or double-clicking an application row
can only open a shortcut installed for the running session. They cannot queue an installation or a trial. The two
featured packages have separate running and next-launch selections. The
private Settings panel displays the saved selection for an installed kit
by reading the same one-byte record as Software Center. It accepts only the
four combinations and supplies the names locally. A status refresh neither
changes the selection nor consumes a trial.

Each document manager runs as its own Linux user. Every launch gets
private sibling directories for Home, compositor sockets and scratch files.
The manager anchors XDG application storage inside Home and removes the
whole launch directory on clean exit. Each app launch checks
the mapped executable and starts a fresh view history. Every credited
image has a matching process and compositor observation. Quit can open
a save dialog. A clean close requires a successful app exit and credit
for the last image. The host checks the process ID and forwards the
reserved zero-revision `DONE` record. After Classic detaches, the
manager retires the process group and verifies that no live process
remains for that user before accepting another launch. A failed
retirement disables just that slot. A lost session can leave a disconnected
window open for inspection. Close it with Command-Q.

**Isolated trial.** On a library launch, `trials.py` consumes a pending
choice before boot. It routes the session to `mousepad/launch.py` instead
of `shared.py`. One trial reuses the Mac W socket with its own input rules
and Linux frame port. Firefox and the shared services are absent. The opt-in
workspace can add D for a trial. The user must choose the volume again
after each boot. No trial inherits a previous sharing decision.

## Install Linux apps into Finder

The opt-in package launcher uses Alpine's `apk` to manage Firefox and
Galculator in shared sessions on Apple silicon.
Keep the build, library and signed downloads in private storage outside git.
Use the prerequisites below, plus Pillow for Classic icons. Supply the Alpine
boot files, ISO, installed Mac system and Retro68 toolchain described below.

From the repository root, create a complete shared build and offline website
even for a Calculator-only session. Use a fresh directory the first time.

```bash
umask 077
tools=SheepShaver/tools/unclassic
apps="$tools/applications"
work="$LAB/library-demo"
mkdir "$work"
bash "$apps/build.sh" "$work" "$RETRO68/powerpc-apple-macos/cmake/retroppc.toolchain.cmake"
COPYFILE_DISABLE=1 tar -cf "$work/site.tar" -C "$tools/web" index.html page.css type.html
shasum -a256 "$work/site.tar" > "$work/site.pin"
linux_apps() {
  python3 "$apps/packages.py" --build "$work" --state "$work/library" \
    --boot "$LAB/boot" --live "$ISO" --system "$SYSTEM" \
    --site "$work/site.tar" "$(awk '{print $1}' "$work/site.pin")" "$@"
}
linux_apps install firefox
linux_apps install galculator
linux_apps list
linux_apps open
```

Open **Gallery → Linux Applications** in Finder. Double-click Firefox or
Calculator. Both can run at once. Try Command-L and Command-F in Firefox.
Command-Q quits the front application. After shutting down Mac OS 9,
`linux_apps remove galculator` removes Calculator from the next session.
`linux_apps install firefox galculator` installs both in one transaction.

The host downloads the selected Alpine repository closure over HTTPS.
A disposable offline Alpine VM resolves dependencies and another installs
and verifies the APKs. The host checks installed desktop entries, ownership
and icon conversion before changing the active library. Desktop commands
and icon names never supply shell input. A package update that changes an
existing app's version requires explicitly removing that app first.
Reinstalling an intact selection is a local check. Reinstalling a damaged
archive resolves the selected set again.

Managed Firefox, Calculator and the combined document apps share the PowerPC data fork from
`UnclassicApp.bin`. Rebuild older clients with `applications/build.sh`
before opening an existing library. The library survives the rebuild.
The host puts a six-byte `UPrf` resource at ID 128 in each application.
Its ASCII version, slot and creator must match a supported combination
(`1WUcWb`, `1CUcCa`, `1MUcMp`, `1AUcAw`, `1GUcGn`, `1RUcRi`, `1LUcWr` or `1PUc20`)
and the running process signature. The client
chooses the matching Mac menus and keyboard mapping before attaching (including
native Edit items `Undo`, `Cut`, `Copy`, `Paste`, `Select All`, and `Find...` in
Firefox, Mousepad, and managed editors; `New Game` / `Undo` / `Quit` in 2048;
and slot-appropriate disabled editing items in Ristretto and 2048).
This check catches packaging errors. It cannot authenticate Classic callers.
The host still enforces the selected ports and fixed command sets.
Standalone Mousepad and the three-app demonstration retain their separate builds.

The library retains approved versions and archives across sessions, including
cached packages after removal. Each open reconstructs the selected packages
in RAM and generates fresh Mac applications with private icon resources.
Only selected applications get launch ports. Linux stays offline. The Firefox profile and Gallery layout are temporary. Only workspace mode keeps the Mac startup clone.
Keep the entire build and input media unchanged while a session is running.
Interactive workspaces have no default time limit. Other sessions default to 15 minutes. This experiment provides no
general-purpose package execution, host clipboard or shared home directory.

## Mac OS 9 Software Center

Run `linux_apps install firefox galculator` once on the host to approve
and verify the offline catalogue. Rebuild the emulator and the shared
clients from the same checkout. Then start with `linux_apps center`.
In Mac OS 9, open **Gallery → Linux Applications → Software Center**.
This is a Classic PowerPC application with native menus, buttons and
icons. It is separate from the optional developer utility for macOS.

- **Open** launches an installed app immediately or activates its window.
- **Install** and **Remove** save your choices for the next Software Center
  session. The current session keeps its applications until shutdown.
- **Undo** reverses one pending change. **Undo Changes** restores the
  running selection. Shut down from Finder and start `linux_apps center`
  again to apply changes.
- Terminal is always included in this mode. It is single-use per boot.

The host stages the two signed packages before the first session.
The offline Alpine VM installs the selected subset in RAM on each boot.
The Classic app can change only the separate two-bit preference for this
approved archive. Any Classic code can make that same choice during a
Software Center session. The host checks both approvals at startup and
accepts at most 64 changes per session. A new archive starts with both
selected. The service never accepts paths, package names, commands or
download requests. It has no Linux port. The host library, `linux_apps open`
and `linux_apps shell` retain their independent selections.

## Browse the Alpine catalogue

The opt-in `library` mode adds a local index to the Classic Software Center.
Use the build directory, function and pinned Alpine media above. Keep the
host library private. Build the emulator and both client sets from one
checkout. Choose a fresh trials output directory.

These instructions use a separate command-line build and its own state.
The [Settings kit](UNCLASSIC-SETUP.md) includes the shared document
worker but omits the standalone Mac trial launcher. In that kit, press
Command-T in Software Center and choose **Open** to start a document
app immediately. Leave the installed kit and its state intact.

```bash
bash "$apps/mousepad/build.sh" "$work/trials" \
  "$RETRO68/powerpc-apple-macos/cmake/retroppc.toolchain.cmake" --library
linux_apps install firefox galculator
linux_apps prepare abiword gnumeric mousepad ristretto
linux_apps prepare bash   # optional Readline shell in library and workspace
linux_apps discover       # inspect signed desktop identities
linux_apps cache abiword gnumeric mousepad ristretto  # optional, pinned builds
linux_apps library
```

Open **Gallery → Linux Applications → Software Center**. The four tabs
distinguish different kinds of availability.

- **Featured** keeps the two managed applications and Terminal.
- **Browse** shows a curated set of desktop candidates. Press and hold
  the category button and drag to **Ready to try** to find prepared trials.
- **Installed** lists the applications available in this shared session.
- **Packages** searches package names in the approved ARM64 main and
  community indexes, including dependencies. Press Command-F, type a
  name, and use Next or Previous to page through results. Escape clears
  the search. Package descriptions stay on the Mac.

The tested snapshot contained 28,519 distinct package names, including
196 curated desktop candidates in seven categories. An entry marked
**Untested** or **Listing only** does not have a launch action. The index
prefers main and the first listed version on duplicates. The actual
featured versions are shown on Featured. Compatibility depends on the
package release, desktop services, dialogs and application process model.

In this mode, choose **Manage** on a Firefox or Calculator search result
to open its controls in **Featured**. For a row marked **Ready to try**,
click **Try Next Boot** and wait for **Trial queued**. Use **Cancel Trial**
before choosing a different trial. Quit the clients, choose **Special →
Shut Down** in Finder and run `linux_apps library` again. Open the selected
app in **Gallery → Linux Applications**. Its isolated Linux guest takes
the place of the shared desktop for that boot. Terminal and Software
Center are absent. Only workspace trials offer Volume Sharing. A second Command-Q
closes the Classic window after the Linux app exits. Shut down and launch
the library again to return to the catalogue. A failure during archive
discovery or workspace disk validation can leave the trial pending. Once
those checks pass, the host consumes the choice before starting the guest.
A later launch failure does not restore it. Some GTK dialogs exceed the
fixed 512 × 384 display. Linux home directories are temporary.

Only the host can run `prepare`. It reuses the parent indexes and matching
APKs, downloads missing dependencies from the fixed Alpine mirror, and
verifies the package transaction and executable owner in offline Linux.
Each approval is tied to the parent archive. Repeat preparation after
changing that archive or a profile's dependencies. A corrupt optional
archive blocks library startup until re-prepared. A pending trial is
specific to the parent and trial digests. Returning to a previous parent
can restore a pending choice. Use `linux_apps cancel-trial` on that parent
to clear it. All Classic code can make a choice among the prepared trials.
The host accepts only fixed selectors and at most 32 trial changes per boot.
No package name, path or executable comes from a Classic request.

The [generic client](../../SheepShaver/tools/unclassic/applications/mousepad/README.md)
checks the approved package's desktop metadata and converts its icons to
Finder resources. It runs a reviewed executable with fixed arguments. New
packages still need a launch profile and product testing. A launcher that
hands off to another process, such as a suite with a separate writer
process, needs additional window ownership checks.

Before publishing a trial and on each library boot, the host discovers
the visible desktop entry and icon pair in each approved archive.
`linux_apps discover` lists those applications without booting a guest.
An entry from a dependency cannot add a Finder action. Missing or ambiguous
entries and changes to a reviewed executable or desktop argument string
fail closed. The catalogue still needs a reviewed profile for each action.

### Persist installed software

Only isolated trials use this cache. Shared document sessions load
their approved archives independently.

`linux_apps cache` builds an installation per selected profile. It verifies
the complete signed archive, checks the installed executable and owner,
then requires two independent cold restores with a mapped window before
publishing the digest. The launcher checks the digest and attaches the
image read-only. Linux restores the installation in RAM without running
`apk add`. Keep the original archive for Finder metadata. Rebuild a damaged
cache with the same command. Never change host inputs during a session.

| Tested package | Packages in snapshot | Image size |
| --- | ---: | ---: |
| AbiWord 3.0.8-r0 | 121 | 512 MiB |
| Gnumeric 1.12.60-r1 | 129 | 512 MiB |
| Mousepad 0.7.0-r0 | 132 | 512 MiB |
| Ristretto 0.14.0-r0 | 248 | 768 MiB |

Only these pinned builds are eligible. The old `cache-abiword` command
and its existing image still work. An installation contains no user
documents or preferences. The GTK profile and independent volume helper
are supplied at boot.

## Persistent Mac workspace

For this walkthrough, use the command-line build above without
`--documents`. Start with no pending trial so Terminal is available.
Use `linux_apps cancel-trial` if you want to clear an earlier choice,
then run `linux_apps workspace`. Use a separate private state directory
for independent workspaces. This opt-in mode keeps a
**writable copy of the complete startup disk**, including system changes,
in `.uc-packages/workspace.dsk` under that state directory. The copy starts
from the supplied stopped system image once. Later launches reuse it,
even if the source changes. The Gallery disk is regenerated every boot.
Use test data only. Do not mount the image on the host.

1. Open **Gallery → Linux Applications → Volume Sharing**. Choose the
   startup disk and click **Share**. Every Linux app in this session can
   read and change that whole volume, including system files. Gallery
   remains a disposable alternative. The guest has no host folder.
2. Keep Volume Sharing open. In Terminal use a fresh name, for example
   `(set -C && echo hello > /mac/Example.txt)`. The [optional Bash shell](#library-appearance-and-shell)
   uses the same sharing approval as ash. Stopping sharing cannot erase
   contents already read into an application or recalled by the shell.
3. In Software Center choose Mousepad and **Try Next Boot**. Quit the
   clients and use **Special → Shut Down** in Finder. Run the same
   workspace command, share the disk again and open Mousepad. Choose
   **File → Open → Mac OS 9** and select the document. Save with Command-S.
4. Finish all transfers before closing the Linux app or stopping sharing.
   An isolated application's exit retires its Linux VM and D connection.
   Shut down from Finder and relaunch the workspace for the catalogue.
   Use the same command on both boots. Using `library` consumes a pending
   choice in the same catalogue without attaching the workspace disk.

Interactive workspaces have no default time limit. VNC tests retain a
900-second limit. Force-quit, Control-C and a timeout can leave the disk
dirty. Keep backups while the guest is stopped. The client cannot provide
a transactional rollback or guarantee power-loss recovery.

### Workspace recovery

Normal shutdown holds the exclusive catalogue lock until the Mac process
group exits. A hard-killed supervisor or an uncertain launch or shutdown
can leave `.uc-packages/workspace.in-use` behind after the lock is released.
Both shared and isolated workspaces refuse a second launch with this marker.
Its PID identifies the supervisor, which can disappear before the Mac.
Check the owned boot slot and its process group, and verify no process
has `workspace.dsk` open with `lsof`. If a guest is still running, shut
it down through Finder. Only after verifying the workspace is stopped
should the owner remove the stale marker. Keep the disk and catalogue.

## Adding a trial profile

Keep a package browse-only until the host can verify its executable and
the worker can attribute every mapped view, including dialogs, to the
approved process. Within `applications/`, check these boundaries together.

1. Choose a fixed package and executable in `mousepad/profiles.py`.
   The manifest supplies the executable and extra dependencies to
   both the resolver and the guest bootstrap. A desktop entry supplies display
   metadata. Never execute its command line.
2. Keep the action IDs in `library_index.py` and `mac/store_library.h`
   aligned. `mac/store.c` maps actions 3–7 to request bytes A–E. Only
   A–D currently have launch profiles. E is reserved for LibreOffice
   Writer. A sixth trial would collide with F (cancel), followed by G
   (status). Version the Mac client, the [bridge](../../SheepShaver/src/include/unclassic_bridge.h)
   and the host handlers in `store.py` and `trials.py` before growing this
   range. Preserve old IDs because a queued request survives boot.
3. Check `test_trials.py`, `test_library_index.py` and the Classic
   `mac/test_store_library.c` fixtures. Rebuild both worker variants
   using the `--library` build command above. Verify
   launch, focus changes, keyboard and menu actions, dialogs and quit
   on `newworld-native-product-v0228` before claiming support.

### Standalone Writer and 2048

The [isolated trial launcher](../../SheepShaver/tools/unclassic/applications/mousepad/README.md#standalone-writer-and-2048-trials)
can stage LibreOffice Writer or GNOME 2048 into a separate offline guest.
These host-selected trials have no Software Center action or shared volume.
Files in their temporary home disappear at shutdown. The standalone
process checks do not authorize a shared desktop slot.

## Share a Mac OS 9 volume with Linux

Use disposable test files. In `volumes` mode all Mac and Linux filesystem
changes disappear at shutdown. Workspace retains the Mac startup disk. The separate Software Center selection
still persists. Use the same offline catalogue, builds and launch function
as above. Rebuild both the emulator and the clients before the first run.

1. Run `linux_apps volumes` or `linux_apps workspace`. Other modes omit D.
2. Open **Gallery → Linux Applications → Volume Sharing**. Select one
   writable volume, such as **Gallery**, and click **Share**. Leave the app
   running. Every app in the Linux VM can read and change files across that
   volume, including files outside any Documents folder. Selecting a system
   volume exposes system files too. Use no secrets.
3. In Terminal try `ls /mac`, then `(set -C && echo hello > /mac/hello.txt)`.
   Look for the file at the top level of the selected disk in Finder.
   In Firefox, click **Mac files** on the offline home page and select
   **hello.txt**. The link opens `file:///mac/` inside the Linux VM.
4. Finish file operations before clicking **Stop Sharing** or quitting
   Volume Sharing. This ends the connection for the rest of the boot.
   Previously read data may remain in applications. Quit the clients
   and shut down from Finder.

Classic File Manager resolves each path on the selected volume. A dedicated
virtio channel carries requests to the Classic app. The Linux helper mounts
FUSE at `/mac` after Share and drops privilege before serving requests.
The host relay has no filesystem operations on guest paths. The emulated
Mac is one trust domain. Other Classic code can impersonate the sharing app.

This pilot lists directories and reads, creates, truncates and writes data
forks. New files are SimpleText documents. It leaves existing resource forks
and Finder metadata under Mac control. Use printable ASCII names of at most
31 bytes per component and 512 bytes per path. Leading dots, slashes within
names, backslashes, colons, aliases and forks over 2 GiB minus one byte are
unsupported. Application files are protected against writes. No permission
changes, new folders, deletion or general rename. Sync requests use
Classic FlushVol on the selected volume. This does not guarantee durable
storage through host power loss.

A new volume client answers a read-only capability probe before Linux
requests directory pages of up to 16 Classic entries. Older peers keep
the scalar protocol. The client yields between bounded transfers. Lookup
and metadata checks still go to the Mac. A scan that skips 64 consecutive
unsupported entries can return an I/O error rather than holding the service
indefinitely or reporting a false end of directory.

For Gnumeric and AbiWord choose **Save As** and a **new filename**
each time. The libgsf save path supports one temporary file per Linux user,
up to eight pending files in all. A file must match
`.gsf-save-XXXXXX` (six ASCII letters or digits), up to 1 MiB, in Linux
RAM. No hidden name reaches the Mac. This reserved name is for a
single libgsf writer. The first owner close seals the temporary file,
so shell redirection or a program that duplicates and closes a descriptor
can fail even on a small write. Finish all writes before closing any descriptor.
A late write before rename fails and blocks publication. If the rename
already succeeded, a stale descriptor cannot change the published file.
It may contain only part of the intended data. Use ordinary names for
Terminal files. A clean temporary file left behind
by an interrupted app may need to be unlinked by its owner or cleared
by shutting down the Linux VM. After close, the helper can publish
to a new name in the same directory. The Mac creates the file exclusively,
holds the same data fork across writes, closes it and flushes the volume.
This is non-atomic. An interruption can leave a partial new file.
Overwriting via rename and syncing the temporary RAM file are unsupported.
Other applications may use incompatible save strategies.

Volume Sharing warns about a write or flush failure reported by the Mac,
or if sharing stops with an unfinished new file open for publication.
Linux-only errors do not reach this window. A refusal can leave the file unchanged. Conversely, closing the window,
a crash or stopping between independent writes can leave incomplete data
without a visible warning. Check the contents before trusting a save.
Retry with a fresh name. Do not edit, rename or replace files in Finder
while the Linux client has them open. Ordinary writes resolve the path
again for each chunk.

Mousepad can edit an existing text file in place. Direct writes use paths
and are independent of the new-file save mechanism. Never edit,
rename or replace a file concurrently across the two systems. A failed
write or timeout can leave partial changes or an uncertain result. Verify
the contents before retrying. There is no automatic conversion of encodings
or line endings.

## Library appearance and shell

The library stages [one GTK 3 stylesheet](../../SheepShaver/tools/unclassic/applications/platinum.css)
over Adwaita in the disposable homes of Galculator and both shared and isolated GTK
document apps. This includes restored AbiWord sessions. The stylesheet controls
bevels, menu selection, spacing and colours. Compact header fields keep
the Save button visible at 640 logical pixels without scaling documents
or changing the pointer transform. The Mac draws the outer
window. Sway decorations, application-specific drawing, Firefox chrome
and website content remain independent. Other toolkits need their own
provider-side styling. No theme files are installed on the host.

**Host-owned application preferences.** Because Linux guest homes and profiles
stay disposable across launches, persistent desktop and application options live
on the host in `.uc-packages/app-prefs-v1.json`, managed by
`app_prefs.py` (`linux_apps prefs show`, `linux_apps prefs set <app> <key> <value>`,
`linux_apps prefs reset [--app <app>]`). The host validates files with `O_NOFOLLOW`,
a `4096`-byte size limit, duplicate-key rejection, and a closed schema
(`desktop.ui_scale` in `compact`/`normal`/`large`, `galculator.show_menu_bar`
boolean, `firefox.text_scale` in `normal`/`large`/`xlarge`), and stages only
static lookup-rendered snippets (`platinum.css`, `galculator.conf`,
`firefox-prefs.js`) into each fresh guest boot without persisting writable
guest config directories. Note that enabling `galculator.show_menu_bar` or
changing `desktop.ui_scale` shifts Galculator's fixed mouse keypad targets
relative to the default layout (keyboard entry continues to work normally).

To add Bash to an existing two-app library, shut down and run
`linux_apps prepare bash` on the host, then `linux_apps library` or
`linux_apps workspace`. The host stages a separate signed package set
against the approved index. It grants no desktop launch slot or disk
access. A new base archive needs a new approval. Other Terminal modes
and libraries without this approval keep BusyBox ash. Bash still starts
in the temporary Linux home. Sharing a disk never makes it a source of
shell startup files or adds it to the command search path.

Open **Gallery → Linux Applications → Terminal**. Run `mkdir Platinum`,
type `cd Pla` and press Tab. After entering the directory, run `pwd`.
Type `mk` and press Up to recall the matching command. Control-C cancels
the line. Try these shortcuts at the Bash prompt.

| Terminal menu | Shortcut | Key sent |
| --- | --- | --- |
| Complete Word | Command-T | Tab |
| Search History | Command-R | Control-R |
| Redraw Line | Command-L | Control-L |

Type part of a previous command during search. Press Command-R again
for an older match or Control-G to cancel. The menu sends keystrokes to
the current foreground program. Other shells and programs may interpret
them differently. Command-K clears the local screen without changing the
input line. Use Command-L to see the line again at the Bash prompt.

Bash keeps up to 500 history entries in RAM and shortens long paths in
the prompt. Use `pwd` to see the full path. Readline scrolls long edits
horizontally and asks before listing 20 or more completions. The Mac
renders eight foreground colours on white. This remains a single ASCII
session with a limited control sequence parser. There are no session tabs,
Unicode rendering or full-screen terminal compatibility guarantees.

## Optional host utility and Linux Terminal

[Software Center](../../SheepShaver/tools/unclassic/applications/center/README.md)
is an optional native macOS window for the private library. It lists installed
versions and offers Install, Remove, Start Mac OS 9 and Start with Terminal.
Package changes run on the trusted host between boots. The shell has no
install authority over this library. Use a fresh shared build including
`terminal` and `build/Terminal.bin` and a matching emulator build.

After the setup above, choose **Start with Terminal** or run
`linux_apps shell` with at least one package installed. In Mac OS 9,
open **Gallery → Linux Applications → Terminal**. The Platinum window
runs an interactive 80 × 24 ASCII shell in the same offline ARM64 VM as
the selected apps. Try `uname -m`, `id`, `stty size` and
`apk info -e firefox galculator`. Command-period sends Control-C and
Command-K clears the local display. Use `exit` and Command-Q to finish.
A new boot is required for another shell. Ordinary `linux_apps open`
does not provision Terminal.

This opt-in experiment trusts the entire Classic guest. Any Classic code
can use the provisioned terminal connection. Only use disposable guests
and never enter secrets. The T stream has separate framing and a one-shot
attach. It cannot inherit Notes traffic or reopen after an interrupted
session. The supervisor forwards bytes without logging commands. Linux
locks the root account and runs the shell under a separate unprivileged
user with a private home and no-new-privileges. These processes still
share a VM, temporary storage and resources. Same-user jobs can signal the
supervisor. Job cleanup is best effort until the VM shuts down.

## Shared Linux applications

The opt-in shared launcher runs Firefox, Galculator and Linux Notes in **one**
offline Alpine VM with separate users and named virtio ports. The Mac sees
three applications. The two graphics clients each own a 512 × 384 Sway
output and return credit after drawing a complete RGB revision. The custom
Notes service owns the document model. Its Mac client draws two Toolbox
windows and sends document operations over the dedicated N stream.

Follow the prerequisites below and extract the two Alpine boot files into
`$LAB/boot` first. Run these commands from the repository root with a new private
directory outside the checkout. The staging command fetches signed packages
on the host. The Linux guest stays offline. The host-selected input hashes
detect changes after staging. Keep inputs private and immutable during use.

```bash
umask 077
tools=SheepShaver/tools/unclassic
apps="$tools/applications"
work="$LAB/shared"
mkdir "$work"
"$apps/build.sh" "$work" "$RETRO68/powerpc-apple-macos/cmake/retroppc.toolchain.cmake"
python3 "$tools/alpine/stage.py" --applications --boot "$LAB/boot" --live "$ISO" --out "$work/repo.tar"
COPYFILE_DISABLE=1 tar -cf "$work/site.tar" -C "$tools/web" index.html page.css type.html
cd "$work"
shasum -a256 repo.tar site.tar > media.pins
cd -
python3 "$apps/catalog.py" "$work/state" install 1 "$work/Notes-1" "$(awk '$2=="Notes-1"{print $1}' "$work/pins")"
python3 "$apps/shared.py" --build "$work" --state "$work/state" --system "$SYSTEM" \
  --boot "$LAB/boot" --live "$ISO" \
  --repo "$work/repo.tar" "$(awk '$2=="repo.tar"{print $1}' "$work/media.pins")" \
  --site "$work/site.tar" "$(awk '$2=="site.tar"{print $1}' "$work/media.pins")"
```

Open Gallery and launch UnclassicCalc, UnclassicWeb and LinuxNotes. Try
6 × 7, Firefox's offline Type test and a short note. Use Command-S to
name a note, Command-2 for the second draft and Command-Q then Cancel to
keep working. The last seven lines are visible. Each note accepts up to
192 characters with a limited ASCII keyboard. Names take 1–16 lowercase
letters or digits. Use only sample text. The broker writes a **plaintext**
archive of saved notes and drafts in the selected private state directory
after each accepted edit. Quitting with Keep Draft retains this checkpoint.
A logical reconnect uses Command-R. Physical loss requires a new boot.

In shared Firefox, Command-L selects the location bar and Command-R
reloads the page. Command-F opens Find, Command-G finds the next match,
Command-A selects all and Command-Z undoes an edit, and Edit offers native
Undo, Cut, Copy, Paste, Select All, Find and Find Next. Choose Navigate →
Refresh Image to request a repaint. The standalone monochrome demo below
keeps its original shortcuts.

Stop the session before changing the catalogue. To test an upgrade repeat
the install command with version 2 and both occurrences of Notes-1 changed
to Notes-2. The two builds use the same schema. The installation reference
survives an update. The catalogue's uninstall operation revokes the old
reference and retains the archive. This launcher requires a visible Notes
installation. Every run builds a fresh Gallery. The reference guards against
stale shortcuts within a trusted Mac guest. It does not authenticate callers.

The shared VM is one failure domain. A Linux failure disconnects its clients
while Finder can continue. The graphics clients use fixed W and C endpoints,
bounded menu grace and one outstanding frame each. Their temporary profiles
are discarded. Do not mix the separate
[Mousepad experiment](../../SheepShaver/tools/unclassic/applications/mousepad/README.md)
with the Firefox Gallery. Mousepad uses W exclusively and shows multiple GTK
windows within one Mac window. Saved Mousepad files disappear at exit.

## Single-application prerequisites and demos

Run from the root of a fresh macOS SheepStation build using the product profile. The launcher expects Python 3.11+ with NumPy for the checks, hfsutils, Homebrew QEMU with HVF, Go and the Retro68 PPC tools with Multiversal Interfaces. The system disk must be an offline, installed 9.2.2 ATA/APM image on an APFS volume supporting clone copies to the temporary directory. The launcher never mounts it. It makes a new copy and a private HFS exchange volume on every run. Do not select a disk in use by another session.

Obtain the [Alpine 3.25.0 aarch64 virt ISO](https://dl-cdn.alpinelinux.org/alpine/v3.25/releases/aarch64/) and verify its detached signature against [Alpine's signing key](https://alpinelinux.org/downloads/). The launcher also checks the kernel, initramfs and optional ISO against fixed SHA-256 digests. Keep all media and generated artifacts outside git. Set SYSTEM, ISO, RETRO68 (the installed toolchain prefix) and LAB (private build directory) to absolute paths. Use a short path for LAB.

```bash
umask 077
mkdir -p "$LAB"
bsdtar -xf "$ISO" -C "$LAB" boot/vmlinuz-virt boot/initramfs-virt
tools=SheepShaver/tools/unclassic
cmake -S "$tools/mac" -B "$LAB/mac" \
  -DCMAKE_TOOLCHAIN_FILE="$RETRO68/powerpc-apple-macos/cmake/retroppc.toolchain.cmake"
cmake --build "$LAB/mac"
"$tools/check.sh"
python3 "$tools/run.py" --system "$SYSTEM" --boot "$LAB/boot" --mac-build "$LAB/mac"
```

Open **Gallery** on the Finder desktop and double-click its application. The launcher takes a shared boot lease and a GUI lease for interactive use. The default timeout is 15 minutes. Shut down the Mac or press Control-C in the launching terminal. Changes to both guests are discarded. The optional `--vnc` mode uses the slot's local test display instead of the interactive GUI. The Mac retains product NAT, disables clipboard sharing and leaves ExtFS off. Linux has no NIC, shared folder, QEMU monitor or writable drive.

| Mode | Guest app | What to try |
|---|---|---|
| Default | Unclassic | Switch between Sunrise and Orbit with Command-1 and Command-2. Open Scene in each, advance the picture, invert it, click to stamp a star and undo with Command-Z. Restore Original appears after an edit. |
| `--terminal --live "$ISO"` | UnclassicTTY | Log in as root on the isolated Alpine live console. Try `uname -m`, `uptime` and `expr 52 - 17`. |
| `--terminal` | UnclassicTTY | Minimal initramfs with a PID 1 shell and no job control. Try `busybox uname -m`. |

The terminal is a fixed 80 × 24 ASCII grid with basic CSI support. Command-K resets the screen parser. OSC strings and unsupported escape commands are ignored. Quitting the terminal retires the Linux connection. A new boot is required to start another terminal.

## Wayland calculator

This separate demo runs the stock Alpine galculator executable on a private Sway output. Build the two extra archives into a new directory. Package preparation downloads from Alpine on the host. It boots Linux twice to resolve and verify the signed packages offline. The package indexes can change. Keep the resolved package list and SHA-256 of your working tar.

```bash
mkdir -p "$LAB/calc"
python3 "$tools/alpine/stage.py" --boot "$LAB/boot" --live "$ISO" --out "$LAB/calc/repo.tar"
"$tools/waylinux/build.sh" "$LAB/calc/helper.tar"
python3 "$tools/run.py" --system "$SYSTEM" --boot "$LAB/boot" --mac-build "$LAB/mac" \
  --wayland "$LAB/calc" --live "$ISO"
```

Open Gallery and double-click **UnclassicCalc**. Try `7x6` and Return, Command-K to clear, and `12.5/5` and Return. Click individual calculator buttons. Command-R requests a complete repaint. Quitting UnclassicCalc retires its session. Launch the demo again for a new connection. The Calculator menu belongs to the Mac client. The separate Sunrise and Orbit experiment demonstrates Linux-provided action labels.

The calculator guest runs in 2 GiB with two virtual CPUs. The ISO, package tar and trusted helper tar are attached read-only in that order as vda, vdb and vdc. The host uses a fixed local login to start the helper before starting the Mac. The helper installs packages into RAM, drops privileges and starts a headless compositor with Xwayland disabled. The GTK button style and initial visibility of the application menu are set through configuration. No galculator code changes are required.

This is one dedicated 512 × 384 monochrome output. The helper checks the focused PID, Wayland shell type and geometry before sending input and around capture. It cannot distinguish every popup within the same client. Calculator keys map to button coordinates for this specific layout. A changed package, theme or font could move those targets. In the calculator, free typing, drag gestures, arbitrary desktop applications and automatic menu discovery are outside this prototype. A display change is sampled on a request. Unsolicited repaints require Refresh.

Each full image uses 24,576 bytes of pixels before hex encoding. After the first complete frame, the helper can send only changed rows, with a consecutive revision. Both receivers validate all rows before publishing an update. A missing or corrupt delta ends the connection. Requesting a full image also permits recovery from a local redraw issue.

## Offline Firefox

Use the same boot and Mac build as above. Make a separate directory for the browser. The fourth read-only disk supplies two local pages. The helper extracts those pages as the unprivileged user. Only use trusted archives. The Linux guest needs 4 GiB and two virtual CPUs. It has no network interface. The normal Mac profile retains its own network settings.

```bash
mkdir -p "$LAB/browser"
python3 "$tools/alpine/stage.py" --browser --boot "$LAB/boot" --live "$ISO" --out "$LAB/browser/repo.tar"
"$tools/waylinux/build.sh" "$LAB/browser/helper.tar" --browser
COPYFILE_DISABLE=1 tar -cf "$LAB/browser/site.tar" -C "$tools/web" index.html page.css type.html
python3 "$tools/run.py" --system "$SYSTEM" --boot "$LAB/boot" --mac-build "$LAB/mac" \
  --browser "$LAB/browser" --live "$ISO"
```

Open **UnclassicWeb** on Gallery. Click **Type test** and type `platinum9sheep42`. Firefox runs the local page's JavaScript to display **PLATINUM9SHEEP42**. Choose **Navigate → Back**, then **Forward**. The Mac client supplies that menu and sends fixed browser commands through a Wayland virtual keyboard. Firefox retains its own tabs and toolbar. Command-L reloads the page. Command-R samples the current image again. Use it when a late repaint or prompt needs to appear. Quitting ends the session.

The browser shares the calculator's dedicated monochrome output and focus checks. It adds a distinct readiness marker to catch accidental archive swaps before Mac boot. Typed letters become lowercase. Digits, space, period, hyphen, Tab, Return, Escape, Backspace, arrows and page navigation are supported. The Mac beeps and drops excess commands when its 32-entry queue fills. Avoid passwords, additional windows and dialogs. A page's user agent can disguise the CPU model. Use the VM and package architecture to identify the platform.

## Design and trust boundary

The host starts an approved QEMU argument vector independently of the Mac. The engine receives a private Unix socket path from the launcher. Only the host chooses executables and storage. The path is not a secret and the private directory is not authentication against other processes under the same account. Do not expose this setup to untrusted clients.

The existing FE67 dispatcher consumes versioned Pascal strings. R and W transfer bytes with a status and count in D0 and up to 12 reply bytes in D1–D3. In the original single-application protocol T requests a fresh single-use session and X retires it. The shared launcher uses version 2 with generation and focus checks for W, C
and the managed document slots (four in `MAGR`, six in `MAGRLP`), plus a
separate R/W-only Notes endpoint. A disconnect retires the affected stream. A warm reset seals the shared session. Nonblocking I/O keeps the emulation thread out of the supervisor's wait loop. The guest handles partial writes and does its own QuickDraw repaint. Reset invalidates an open connection. There is no coordinated snapshot support. Avoid suspend, restore and live media changes.

The original drawing, terminal and monochrome demos each get one guest executable, a distinct Linux boot and a separate protocol. Never feed an interactive shell into the graphics decoder. The scene experiment runs a custom Go application as Linux init. It owns the image, revision, undo and invert state, and a small list of named actions. Mac OS 9 owns native windows, menu tracking, keyboard shortcuts and selection. A bounded parser rejects unknown action IDs, invalid label characters, duplicate actions and inconsistent revisions before replacing a backing image. Linux and Mac both retain one drawing per window. While a frame is in flight, further edits wait for completion or are ignored. The raw protocol prioritizes inspectability over streaming performance.

## Measuring response time

The managed Firefox worker requests a 120 Hz **headless Linux output** once
at startup. The compositor can decline it. Calculator, document apps and
Mac display settings keep their existing modes. Each ownership check still
reads a fresh Sway tree. The worker uses a bounded IPC reply instead of
launching a process for each check. Capture alternates two Wayland frame
IDs and requires the compositor’s deletion acknowledgement before reuse.

The encoder reuses buffers within one worker and finishes a separate
compressed stream per frame. Only one revision can be in flight. The Mac
publishes validated changes by row into its retained QuickDraw image.
Invalidation covers the changed area and status strip. QuickDraw can still
redraw any exposed region after another window moves. A draw credit follows
`EndUpdate`. It lets the sender advance and says nothing about host display
timing.

On macOS, the native SDL window can wait another main-loop interval
after the redraw thread has staged a changed frame. For a paired launch,
a successful off-thread refresh enqueue also posts an empty main-queue
callback. It gives Cocoa a reason to return to the SDL event pump. The
existing generation-checked SDL callback still owns presentation. The
wake holds no surface, window or driver state and may arrive late.
It applies to all queued refreshes in that session, including cursor
damage. Hidden windows, headless drivers and inactive main loops keep
their existing scheduling. Guest VBL and scanout cadence are unchanged.

For a scheduling experiment append `--poll-firefox` to the
`applications/build.sh` command before preparing a new kit. Omit it for
the control build. The managed Firefox client briefly requests zero sleep
from `WaitNextEvent` after sending foreground input. It still processes
Toolbox events. A complete frame, loss of focus, three guest ticks or 128
passes end the burst. Compare both idle and active CPU use before choosing
this option. Keep the original kit and its pinned clients together.

The independent `--group-firefox` option on `applications/build.sh`
requests buffered register transfers in the managed Firefox client.
Both flags default off and may be combined. Before GET, Q probes the
current W generation with a zero token. A UCW1 reply enables B reads
of up to 24 bytes via D1 through D6. An older host rejects Q and the
client retains 12-byte R reads. Never retry B as R after a failed transfer.

A single Mixed Mode call now performs up to four B reads. Short reads,
empty polls and errors end a group. The guest still checks the clock
after at most 1,536 bytes and yields after at most 24,576 bytes per
pass. The host drains the same per-generation queue for R and B. Only
bytes returned count toward first-frame credit. These changes reduce
the number of crossings for full groups. They establish no latency bound.

For repeatable measurements use a fresh product-profile Mac, private
startup disk and the offline Firefox **Type test**. Alternate A and Backspace
after warm-up, first alone and then with six other apps and Software Center
open. Verify the reflected uppercase output outside the blinking caret.
Measure isolated keys separately from sustained typing. Record missed
responses and tail latency as well as the median.

- Use the same host monotonic clock for emulator key delivery, transfer
  boundaries and successful SDL submission of the matching pixels. Track
  actual texture updates through partial damage. Reset after a mode change.
- Pair `COLOUR` and `DRAW` by slot, launch and revision. They mark
  completion of host conversion and receipt of the Mac credit. Their
  difference excludes conversion time. Treat ambiguous matches separately
  from the end-to-end series.
- Record VNC polling separately. Neither VNC nor SDL establishes physical
  key-to-display latency. Repeat across boots and track host contention.

### Locating intermittent typing stalls

Time these boundaries separately before attributing a slow key to the
keyboard bridge, the browser or the renderer. Use an isolated diagnostic
build with a fixed synthetic workload. Keep traces private. Record only
timestamps, counters and the test region match, never command payloads.

1. On the host, start at ADB injection. Record the successful Mac send,
   start of relay forwarding, receipt of a complete compressed record, first and
   last Mac reads, draw credit and matching SDL return. The interval
   before the first read includes conversion and guest scheduling.
2. Within the Linux worker, use one monotonic origin. Record input
   dispatch, completion of the virtual keyboard write, screencopy ready,
   RGB conversion, ownership validation, encoder start and completion
   of compression before Base64 encoding and output.
   Carry these stamps with the matching revision in the diagnostic build.
   An unrelated redraw can arrive after a key. Only interpret worker
   intervals for unambiguous frames with the expected reflected pixels.
   The wait after the write includes application and compositor work.
   Never subtract absolute guest timestamps from host timestamps.
3. Alternate control and candidate boots. Record host load over each
   timed block and repeat under comparable load. A separate timer can
   reveal scheduling gaps, but timely execution of that timer does not
   prove either VM received CPU time. Keep overloaded runs separate.
4. Verify the foreground field and the background applications before
   each block. Wait for the expected pixels before sending the next
   isolated key. Retain late samples, report timeouts and clear the field
   before testing bursts. The offline field holds only 16 characters.

The shared-lease Firefox traces locate individual stalls before the Mac
sent the key, between Linux keyboard write and capture, and after the
relay received a frame. They cannot establish a speedup for a 240 Hz
request or batched keyboard packets. Keep the 120 Hz request as the
control. For timing comparisons follow the [whole-host admission and
interference rules](HOW-WE-WORK.md). A slot lease and matching pixels
alone qualify only the functional result.

To test scheduling, change one setting per boot. Compare
`NS_THREAD_QOS=observe` with `interactive` at fixed VM size, then vary
the Linux vCPU count at fixed QoS. Check QoS readbacks for the CPU
and tick threads and the scheduler pump when present. Count the
companion's HVF CPU threads. A requested class
does not guarantee CPU time. Process totals combine multiple threads
and cannot identify which one delayed a particular key.

## Architecture and next decisions

Keep one offline VM with a private user and Sway session for each
graphical worker. [Capture](../../SheepShaver/tools/unclassic/waylinux/damage.go)
reads an output and [input](../../SheepShaver/tools/unclassic/waylinux/keyboard.go)
targets a seat. Combining workers in one compositor could expose pixels
from another application or send a key to the wrong window. Revisit
this if per-worker memory, CPU or launch costs dominate. First require a
broker that enforces surface and input ownership across popups, focus
changes, crashes and relaunches. Keep Mac clipping and redraw in QuickDraw.

Test transport changes independently on the same workload.

- Measure the negotiated read-ahead per [session](../../SheepShaver/src/include/unclassic_sessions.h).
  Preserve the 12-byte legacy limit. Count only bytes returned to the Mac
  toward the first frame and discard buffered data on retirement. Compare
  socket calls and key-to-paint times separately.
- If the client often sleeps through available data, test one cooperative
  wake when a queue becomes readable. Cancel stale wakes on revocation
  or reset and keep the Toolbox fallback.
- For scrolling and video, compare changed tiles against full revisions
  before adding shared memory. Exercise occlusion, delayed credit and
  full redraw after resynchronization.

The shared frame client compiles directly for each Mac target. The two
editor workers compile the same Go capture and keyboard sources as the
browser with separate input policies. Only editors send a focus record
with each revision. `check.sh` exercises both editor variants.
`trials.SessionPlan` validates the library or trial identity and its allowed
channels before launch. The provider adapters still use Python namespaces.

- Move the remaining provider options into typed adapters before adding a
  second OS. Keep Alpine and Sway checks inside the Linux implementation.
  Resolve a reviewed application ID to a launch profile. Keep the channel
  slot, launch generation and window ID distinct. Never accept a guest-supplied
  executable, shell command or host path. Keep package and volume grants
  separate.
- Derive per-app menu capabilities from the reviewed profile. Generic
  editor actions still depend on each app's shortcut support.
- Keep application identity, window lifetime, focus and menus separate from the VM provider. The drawing demo and Notes each have two windows in one Mac process. The shared launcher gives each application its own process. A future adapter needs explicit generation IDs, popup ownership, modal state and cancelable close.
- Treat global menus as a capability. KDE AppMenu, a custom export and Windows accessibility actions require different validation. Leave unsupported controls in the client. Never dispatch a privileged action by matching a translated label.
- For a Windows experiment use a dedicated user session, per-window capture and an explicit focus check before input. Stop at secure desktops and protected content. VM provisioning and licensing remain separate decisions.
- Measure input through paint and the cost of busy redraws before adding a bulk transfer or shared aperture. The terminal and scene transport establish no video-rate claim.
