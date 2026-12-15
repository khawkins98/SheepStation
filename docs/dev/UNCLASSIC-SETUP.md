# UnClassic on a new Mac

The private Apple silicon build offers Linux apps in the New Mac Setup
Assistant. The local offline kit supplies the runtime. Ordinary packages
without the development feature or kit omit the step. The kit also includes
a separate demonstration workspace.

## New Mac Setup Assistant

1. Open **New Mac.command** in the prepared kit, or choose **File → New Mac**
   in that copy of SheepStation. Use a universal Mac OS 9.2.2 installer and
   the ROM from the media. Choose a fresh disk and name your Mac.
2. On the **UnClassic** page, **Install UnClassic on this Mac** starts
   checked. **Learn more about UnClassic** opens an offline guide without
   changing that choice. Clear the checkbox to skip Linux apps. **Back** preserves your choice.
   Review the selection and choose **Create** or **Create & Start**.
   Cancelling the assistant before creation installs nothing. Imports,
   duplicates, older systems and custom ROMs skip this option.
3. Finish the normal Mac OS installation and startup check. The next
   ordinary start opens **Gallery → Linux Applications** in Finder.
   Open **Software Center** or double-click an app. Allow extra startup
   time for an offline Linux VM configured with 4 GiB of RAM. Keep the
   kit and checkout in place.
4. Sharing starts off. **Volume Sharing** grants all Linux apps read and
   write access to one entire selected Mac volume, including system files.
   Use disposable files. Save and quit the apps before **Stop Sharing**.
   Shut down from Finder and start again for a new session.
5. On a stopped Mac with UnClassic installed, use **Mac Settings → General**
   to turn it off or back on. Turning it off keeps documents and installed
   app choices. This control is independent of the standalone workspace
   controls in SheepStation Settings. A Mac created with the option cleared
   has no runtime to switch on.

When an Exchange disk or optical image is attached on device 1, Gallery is
omitted so your chosen medium keeps that slot. The UnClassic companion and
`NS_UNCLASSIC_DIR` (`uc3` and non-graphical service sockets) remain attached, so
application shortcuts copied to your Mac startup disk continue to work even when
booting with a CD or Exchange disk. Start without those media when you need
Gallery generated on device 1. New Classic and restored snapshots run without the
companion. Suspend and snapshot capture are unavailable while Linux is
attached. If the kit is missing or damaged, turn UnClassic off in General to
start the Mac alone.

### Process and storage ownership

SheepStation owns the new Mac, its startup disk, PRAM and console. During
creation, the host verifies and clones only the Linux packages, helper
programs and launch media into a private directory under `Macs` in the
kit. The library stores an opaque installation ID and the on/off choice.
The companion never receives the Mac disk path. The original installer
inventory is required for verification. A failed installation or deletion
of a Mac can leave runtime files under `Macs`. Preserve them until you
verify which installations still reference them.

On a normal installed boot, `unclassic_mac.rs` prepares the Linux workers
outside the running Mac lock. `companion.py` returns the disposable Gallery
directory only after checking worker identities. The launcher checks
the selection again under storage ownership. A private pipe ties the
workers to the Mac. Closing it retires Linux and releases the temporary
disk. The existing standalone workflow below has a different owner.

## Separate demonstration workspace

1. Open **UnClassic Settings.command**. In **SheepStation Settings** choose
   **Install UnClassic**. Setup verifies the local files, makes a private
   startup disk and turns the integration on. It does not boot either VM.
   An existing installation instead offers **Connect Workspace** to reconnect.
2. Choose **Open Workspace**. The host needs a free boot slot and the GUI
   lease. The Linux VM starts first. Its user accounts, homes and installed
   filesystem live in RAM. Linux runs offline. Mac OS 9 keeps product NAT.
   The Mac window appears after the workers are ready.
3. In Finder, open **Software Center** in the **Linux Applications**
   window. If the window is closed, open **Gallery → Linux Applications**.
   **Installed** shows the shortcuts available now. Double-click an app
   row to open it. Or type to search, use the arrow keys to select a result
   and press Return or Command-O to open an installed app.
   Command-T shows the four document apps. Command-F searches the approved
   package index. A listing by itself cannot install or run code.
   **Install** and **Remove** queue changes to Firefox and Calculator.
   Check the names at the bottom of the window. **Undo** cancels one
   change and **Undo All** restores both choices. Command-Z leaves
   package changes alone while you search. **Next launch** in SheepStation
   Settings shows the saved choices for an installed document workspace.
   To apply the changes, shut down from Finder and use **Open Workspace**
   again. Terminal, Mousepad, AbiWord, Gnumeric and Ristretto stay installed.
4. Save documents on the Mac startup disk to keep them between launches.
   Choose **File → Open Volume Sharing…** in a document app or Software
   Center, even with a Linux Save dialog open. You can also click **Volume
   Sharing…** on the **Installed** tab or open the **Volume Sharing** icon
   in Finder. Select the volume
   marked **Startup disk** and click **Share**.
   This grants **every Linux app read and write access to the whole selected
   volume**, including system files. Use only a disposable test system
   without secrets. GTK file choosers have a **Mac OS 9** bookmark.
   Terminal sees the same volume at `/mac`. Keep Volume Sharing open.
   The Gallery disk is rebuilt every boot.
5. For Gnumeric and AbiWord use **Save As** and a fresh name each time.
   Use simple printable ASCII names. Review [file limits and recovery](UNCLASSIC.md)
   before trying any existing document. Files in Linux **Home** disappear when you quit the app.
   Avoid concurrent edits, moves or renames in Finder while a file is open
   in Linux. Use the default document format. Gnumeric’s file-type popup
   can be clipped at the bottom of the screen. Escape cancels the popup.
   After an interrupted save, check the file and retry with a new
   name. Reopen the Finder folder if the listing has not updated.
6. Quit the Linux apps, wait for saves to finish, then choose **Stop Sharing**.
   Stopping cannot revoke data already read. In Finder use **Special →
   Shut Down** and wait for the Mac to close. Use **Open Workspace** in
   SheepStation to start another session with sharing off. **Special →
   Restart** does not renew sharing.

**Terminal** can open up to 12 times per documents workspace boot.
Command-Q ends jobs and deletes the temporary home. If you type `exit`,
quit the window before reopening. Save anything important on the shared
Mac disk first. Keep secrets out of the test workspace.

## Turn off or uninstall the integration

In **SheepStation → Settings** (Command-comma), **Disable** prevents new
workspace launches. **Enable** restores the connection. **Disconnect**
uninstalls the registration. None of these buttons terminates an active
session or deletes the workspace, its packages, the setup media or any
documents. Independent command-line tools remain independent. Quitting
SheepStation alone does not shut down the workspace.

Never attach the workspace disk to a different Mac or launch it separately.
For backup, shut down first and confirm no process is using the disk.
Keep the installation directory intact. If Settings cannot verify the
installation record, it cannot determine activity or remove a registration.
Confirm shutdown before recovering the original folder and its record.
The working disk lives at `Workspace/state/.uc-packages/workspace.dsk`.
Its installation record binds the original directory, configuration and
disk identity. Moving the folder, substituting a backup disk or deleting
a receipt can require manual recovery. When available, expand **Workspace
location and recovery** to copy the expected path. If media verification
fails before Setup creates the Workspace folder, correct the source and retry. If Setup already created a Workspace folder it cannot
resume in that folder. Preserve the entire installation for recovery.
Never replace a missing disk automatically.
See [workspace recovery](UNCLASSIC.md#workspace-recovery) for a stale
in-use marker. There is deliberately no erase button.

## Prepare a kit on the development Mac

Keep all media, manifests, build products, logs and paths private and
outside git. Use a reviewed, stable checkout with a current emulator.
The launcher depends on that checkout at runtime. It is not a distributable
application bundle. The local user must trust the launcher, the checkout
and the host-prepared installation directory. The webview supplies only
a fixed action. It cannot choose an executable, pathname or URL.

Start with the [local package build](UNCLASSIC.md#install-linux-apps-into-finder)
and [approved document profiles](UNCLASSIC.md#browse-the-alpine-catalogue).
The export source uses `$work/state` for the package library. Set the
`--state` argument of the staging/catalogue commands accordingly **before**
preparing packages. Build all Milestone 1 artifacts together with
`applications/build.sh` (`uc-mux`, `UnclassicApp.bin`, `SoftwareCenter.bin`,
`Terminal.bin`, `VolumeShare.bin`, `terminal`, `volume`). Legacy `helper` and
`trials/library-helper` kits are retired and refused at verification/launch;
rebuild and re-export with `uc-mux` when upgrading an older kit. Run
`linux_apps --documents workspace` once and shut down from Finder. Use the same
build and private media for export. Set `SYSTEM` to the original clean, stopped
system image and `SYSTEM_SHA256` to its independently verified digest.

From the repository root, build the Settings executable in a dedicated
Cargo target directory. Use a fresh `unclassic-dev` build from this exact
checkout. The binary embeds the path to its original workspace controller.
The helper checks the staged copy for the development feature marker
and this checkout’s absolute controller path without running the GUI.
These strings catch common build mix-ups. They cannot establish provenance
or distinguish stale builds of the same checkout.
Dependency installation and builds may need network access. The preparation
helper and installer use local inputs only.

Use canonical absolute paths on the same APFS
volume. Choose a new installation directory under a private parent
you own (mode 0700). Keep the checkout in place after preparation.

```bash
umask 077
apps="$PWD/SheepShaver/tools/unclassic/applications"
target="$LAB/unclassic-gui-build"
installer="$LAB/Unclassic"
(cd SheepStation && pnpm install --frozen-lockfile && pnpm vite:build && cd src-tauri &&
    cargo build --locked --release --features unclassic-dev --target-dir "$target") || exit 1
/opt/homebrew/bin/python3 -I "$apps/prepare_kit.py" \
    --source "$work" --destination "$installer" --gui "$target/release/silicon-sheep" \
    --boot "$LAB/boot" --live "$ISO" --system "$SYSTEM" --system-sha256 "$SYSTEM_SHA256"
```

The helper reads `site.tar` and its `site.pin` from the build. The pin must
name the canonical absolute path to the archive. To use
an existing source `kit.json`, replace `--boot`, `--live` and `--system`
and their values with `--use-kit-json`. Keep `--system-sha256` in both cases.
Preparation leaves the source untouched and refuses existing destinations,
including interrupted attempts. Investigate failures and choose a fresh
destination before retrying.

The helper writes **New Mac.command** beside **UnClassic Settings.command**.
Both launchers use the preserved feature build and a separate preferences
home in `gui-home`. Preparing a kit creates no working Mac. Choose the
New Mac assistant for your own installation or SheepStation Settings for
the demonstration workspace.

The installer pins a private manifest separately from its payload.
Export reads a stopped, locked library and copies only approved archives,
selected helpers, boot media, offline site and clean system seed. It excludes
the writable workspace disk, pending trial, cached installations and logs.
The installer verifies the payload before creating the destination, uses
APFS clones and checks each clone against its digest. After installation,
Settings checks required files and approval records before opening the
workspace. Launch still performs full validation.
Quarantined files and unexpected extra metadata are refused. Keep the
original media and launcher available. Keep extra files, including Finder
metadata, out of `Media`. A prepared `kit.json` root can also
be connected directly, skipping installation.

See [the session architecture](UNCLASSIC.md#how-a-session-fits-together)
for ownership and protocol boundaries.

## Verify an installed test Mac

Use a disposable golden-path library with one installed Mac created with
UnClassic enabled. Keep its original kit and an app built with both
`ui-test` and `unclassic-dev` available.
From `SheepShaver/e2e`, with the desktop unlocked, run

```sh
NS_UNCLASSIC_KIT="$kit" .venv/bin/python run_golden_path.py \
  --stage unclassic --package-binary "$binary" --library "$golden_work/VMs" --work "$golden_work"
```

Use absolute paths. This optional stage opens Calculator and Mousepad
through Finder. It checks the window geometry and guest pixels, shuts down
the Mac and waits for Gallery cleanup. Each attempt gets its own directory
under `artifacts` for the cropped images and completion record. The standard
`--all` chain does not require the private kit.
