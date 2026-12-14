# Mousepad on a disposable Linux desktop

Run one unmodified Alpine Mousepad package in a private Sway compositor. The
Mac application supplies native File and Edit shortcuts. Its one QuickDraw
content area shows the entire 512 × 384 Linux output, including tiled windows
and GTK dialogs. The GTK menu remains accessible too.

**Use sample text only.** Linux runs in RAM with no network or host folder.
All files, including files saved under Home, disappear on disconnect, Linux
exit, timeout or Mac shutdown. Start a new session to relaunch the app.
Use a trusted Mac system image. This isolated Gallery reuses the W slot and
must never be mixed with a Firefox launcher or other untrusted Mac clients.
The slot does not authenticate the Mac application.

## Stage, build and launch

Follow the [UnClassic prerequisites](../../../../../docs/dev/UNCLASSIC.md)
for Apple silicon, the product emulator, Python with NumPy, QEMU, Go,
Retro68 PPC, hfsutils and the pinned Alpine boot files. Run below from
`SheepShaver/tools/unclassic/applications/mousepad`. Set these absolute paths
in your shell first.

| Variable | Input |
| --- | --- |
| `WORK` | Fresh private directory outside the checkout |
| `PPC_TOOLCHAIN` | Retro68 PPC CMake toolchain file |
| `BOOT` | Directory containing vmlinuz-virt and initramfs-virt |
| `LIVE` | Alpine 3.25 aarch64 virt ISO |
| `SYSTEM` | Your stopped universal Mac OS 9.2.2 system disk for cloning |

The staging command fetches official packages on the host. Its diskless
Alpine guests resolve and verify the packages offline. Keep the SHA-256
printed for the completed archive. To use an already verified repository,
supply that same archive and its previously recorded digest.

```sh
umask 077
python3 ../../alpine/stage.py --mousepad --boot "$BOOT" --live "$LIVE" \
    --out "$WORK/repo.tar"
bash build.sh "$WORK/products" "$PPC_TOOLCHAIN"
python3 -m unittest -v test_mousepad
```

Set `REPO_SHA256` to the verified digest, then launch.

```sh
python3 launch.py --system "$SYSTEM" --boot "$BOOT" --live "$LIVE" \
    --build "$WORK/products" --repo "$WORK/repo.tar" "$REPO_SHA256"
```

The launcher acquires the boot and GUI leases and starts the offline editor
before starting the Mac from a disposable clone on
`newworld-native-product-v0228`. Use `--vnc` for the slot test harness or
`--timeout SECONDS` to change the 900-second Mac timeout. Leave the input
files unchanged during the run.

Open **Gallery → Mousepad**. Type two lines and choose **File → Save As**.
Save a sample file in Home, then choose **File → New Window**. Type a
different line there. Use Command-W, cancel the GTK prompt and keep typing.
Click the first pane, close the saved document and reopen it with Command-O.
Try Command-Q with the other document still unsaved. On editor exit, close
the disconnected Mac wrapper with Command-Q and shut down the Mac.

## Architecture and limits

The Classic client compiles the shared frame source with editor menus.
The Go workers use the common capture loop and key mapping directly.
Only the editor workers bind a frame to a view and emit UT records.
Build into a fresh products directory. Both workers run Go tests and
Linux ARM64 vet when building with `--library`.

The host accepts only the Mousepad executable marker and fixed command
vocabulary. Each UT row contains revision, PID, active node, tiled count and
floating count, followed by one RGB frame. The adapter compares Sway focus
before and after capture, retries transitions, rejects obsolete refreshes
and checks delivery against the acknowledged view. Rapid focus round trips,
same-view tabs and internal popups can evade the sampled identity check.
No general-purpose text input, durable documents or arbitrary app launching
is provided. Teardown closes the Linux side independently of Finder.

## Isolated application trials

Add `--library` to the build command to build a second worker and a
single reusable Classic application. This retains the standalone Mousepad
targets. Supply an approved repository and its digest from the same
verified staging transaction.

```sh
bash build.sh "$WORK/products" "$PPC_TOOLCHAIN" --library
python3 launch.py --app abiword --system "$SYSTEM" --boot "$BOOT" --live "$LIVE" \
    --build "$WORK/products" --repo "$WORK/repo.tar" "$REPO_SHA256"
```

Open **Gallery → Linux Applications → AbiWord**. Each trial has exactly one
application. Other experimental profiles are `gnumeric`, `mousepad` and
`ristretto`. These profiles identify launch candidates, without guaranteeing
that their windows fit or that every generic menu command works. All storage
is temporary in this standalone launcher. For an explicitly selected
Mac volume use the [workspace launcher](../../../../../docs/dev/UNCLASSIC.md#persistent-mac-workspace).

The host checks a fixed label against a unique visible desktop entry in
the pinned package. Its icon name identifies hicolor PNG members in that
archive. Desktop arguments are never executed. The window uses the bundle
name. In an ordinary trial Linux verifies the
package signature and executable owner, then an unprivileged process
launches the exact compiled executable without arguments. The host checks
the mapped executable against the selected profile before the Mac starts.
All top-level windows and dialogs must belong to that same PID. A package
version that changes the Gnumeric executable target needs a profile update.
Packages that delegate to subprocesses need separate process verification.

## Standalone Writer and 2048 trials

Use the same prerequisites and a fresh output directory. Set `APP` to
`libreoffice-writer` or `gnome-2048`. Stage one archive per application.
The Writer trial includes the GTK plug-in and allows up to 384 packages
and 448 MiB of compressed packages in its standalone resolver. Both
trials use a 4 GiB diskless guest. Keep the staging digest.

```sh
umask 077
APP=libreoffice-writer
python3 ../../alpine/stage.py --boot "$BOOT" --live "$LIVE" \
    --trial "$APP" --out "$WORK/$APP.tar"
bash build.sh "$WORK/products" "$PPC_TOOLCHAIN" --library
# Set SHA256 to the digest printed by the successful staging run.
python3 launch.py --app "$APP" --boot "$BOOT" --live "$LIVE" \
    --system "$SYSTEM" --build "$WORK/products" --repo "$WORK/$APP.tar" "$SHA256"
```

Open **Gallery → Linux Applications**, then open **Writer** or **2048**.
Try Command-S in Writer with a disposable document or use the arrow keys
in 2048. The game inherits the editor template's menus. Some menu items
have no useful equivalent in the game. Use Command-Q to leave the app,
close the Mac wrapper if needed and shut down from Finder.

**Everything saved in these trials is discarded on exit.** The trials
have no shared volume, prepared installation layer, Software Center
action or managed launch slot. Each gets its own offline guest and
private output. The worker starts Writer directly. A fresh profile can
request one restart with exit code 81 before the first window maps.
Only the new direct child can pass the executable and focus checks.
