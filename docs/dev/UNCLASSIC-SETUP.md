# Unclassic development workspace

This is an opt-in Apple silicon experiment. A special SheepStation build
starts a separate Mac OS 9.2.2 workspace with offline Alpine Linux
applications. Normal Macs keep their existing configuration. The workspace
uses the checkout's emulator and product profile, independently of the
emulator chosen for other Macs.

## First use

1. Open the dedicated launcher. In **SheepStation Settings** choose
   **Install Unclassic**. Setup verifies the local files, makes a private
   startup disk and turns the integration on. It does not boot either VM.
   An existing installation instead offers **Connect Workspace** to reconnect.
2. Choose **Open Workspace**. The host needs a free boot slot and the GUI
   lease. The Linux VM starts first. Its user accounts, homes and installed
   filesystem live in RAM. Linux runs offline. Mac OS 9 keeps product NAT. The Mac window appears after the workers are ready.
3. In Finder, open **Software Center** in the **Linux Applications**
   window. If the window is closed, open **Gallery → Linux Applications**.
   **Installed** shows the shortcuts available now. Type to search, use
   the arrow keys to select a result and press Command-O to open it.
   Command-T shows the four document apps. Command-F searches the approved
   package index. A listing by itself cannot install or run code.
   **Install** and **Remove** queue changes to Firefox and Calculator.
   Check the names at the bottom of the window. **Undo** cancels one
   change and **Undo All** restores both choices. To apply the changes,
   shut down from Finder and use **Open Workspace** again.
4. Save documents on the Mac startup disk if they should survive restart.
   Choose **File → Open Volume Sharing…** in Software Center or open the
   **Volume Sharing** icon. Choose the startup volume and click **Share**.
   This grants **every Linux app read and write access to the whole selected
   volume**, including system files. Use only a disposable test system
   without secrets. GTK file choosers have a **Mac OS 9** bookmark.
   Terminal sees the same volume at `/mac`. Keep Volume Sharing open.
   The Gallery disk is rebuilt every boot.
5. For Gnumeric and AbiWord use **Save As** and a fresh name each time.
   Use simple printable ASCII names. Review [file limits and recovery](UNCLASSIC.md)
   before trying any existing document. Linux home files are temporary.
   Avoid concurrent edits, moves or renames in Finder while a file is open
   in Linux. After an interrupted save, check the file and retry with a new
   name. Reopen the Finder folder if the listing has not updated.
6. Quit the Linux apps, wait for saves to finish, then choose **Stop Sharing**.
   Sharing cannot resume until the next boot. It cannot revoke data already
   read. In Finder use **Special → Shut Down** and wait for the Mac to close.
   The next boot starts with no shared volume.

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

For backup, shut down first. Keep the installation directory intact.
The working disk lives at `Workspace/state/.uc-packages/workspace.dsk`.
Its installation record binds the original directory, configuration and
disk identity. Moving the folder, substituting a backup disk or deleting
a receipt can require manual recovery. A partial installation must be
investigated before retrying. Never replace a missing disk automatically.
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
`--state` argument of the example function accordingly **before** preparing
packages. Prepare Firefox, Calculator and all four document apps. Bash is
optional. Run `linux_apps --documents workspace` once and shut down from
Finder. Use the same build and private media for export. The source root
must have a private `kit.json` containing the absolute `boot`, `live`,
`system` and `site` paths, the site's lowercase `sha256`, and the boolean
`documents` set to true. Use the original clean, stopped system image as
`system`. Supply its separately verified digest as `SYSTEM_SHA256`.

With `work` and a new `installer` on the same APFS volume, run these
commands from the repository root. The installer path must be canonical.
Rebuild the emulator and helpers together, including Terminal, and export
fresh media for a new installation. Older helpers cannot start the managed
shell. Preserve existing workspace directories.

```bash
umask 077
apps="$PWD/SheepShaver/tools/unclassic/applications"
python3 - "$work" "$LAB/boot" "$ISO" "$SYSTEM" <<'PYKIT' || exit 1
import json, sys
from pathlib import Path
work, boot, live, system = map(Path, sys.argv[1:])
site = work / "site.tar"
with (work / "kit.json").open("x") as out:
    json.dump(dict(boot=str(boot.resolve()), live=str(live.resolve()),
                   system=str(system.resolve()), site=str(site.resolve()),
                   sha256=(work / "site.pin").read_text().split()[0],
                   documents=True), out)
PYKIT
mkdir "$installer" || exit 1
pin=$(/opt/homebrew/bin/python3 -I "$apps/provision.py" export \
    --source "$work" --system-sha256 "$SYSTEM_SHA256" \
    --destination "$installer/Media") || exit 1
printf '%s\n' "$pin" > "$installer/install.sha256"
(cd SheepStation && pnpm install --frozen-lockfile && pnpm vite:build && cd src-tauri &&
    cargo build --release --features unclassic-dev) || exit 1
NS_UNCLASSIC_KIT="$installer" SheepStation/src-tauri/target/release/silicon-sheep
```

The installer pins a private manifest separately from its payload.
Export reads a stopped, locked library and copies only approved archives,
selected helpers, boot media, offline site and clean system seed. It excludes
the writable workspace disk, pending trial, cached installations and logs.
The installer uses APFS clones and checks each clone against its digest.
Quarantined files and unexpected extra metadata are refused. Keep the
original media and launcher available. Keep extra files, including Finder
metadata, out of `Media`. A prepared `kit.json` root can also
be connected directly, skipping installation.

See [the session architecture](UNCLASSIC.md#how-a-session-fits-together)
for ownership and protocol boundaries.
