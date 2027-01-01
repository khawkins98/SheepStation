# Public release candidate: manual test on a clean Mac

> **Status:** Active · **Created:** 2026-10-19 · **Private tracking:** [#2597](https://github.com/khawkins98/NewSheep/issues/2597) (continuation of [#2529](https://github.com/khawkins98/NewSheep/issues/2529))
> **Target** is SheepStation `v1.0.0-rc.5` in `khawkins98/SheepStation`.
> Test the final RC5 zip on a clean second Mac. Use RC4 as the starting point for the
> separate upgrade check. The October alpha simulation is historical evidence.

What the release app is and how it is packaged:
[SheepStation README, Release app with a built-in engine](../../SheepStation/DEVELOPMENT.md#release-app-with-a-built-in-engine).
The release operator prepares the artifact and its identity on a **build Mac**. The tester needs
a clean Apple Silicon **test Mac** (step 3), the operator's release details, and the universal
Mac OS 9.2.2 installer image
([INSTALLER-MEDIA.md](../INSTALLER-MEDIA.md)).

Without a second Mac, a [throwaway virtual Mac](VIRTUAL-MAC.md#test-a-release-zip) can settle about half of the rows.
Say in the report that it was virtual.

## What a run settles

| ID | Claim | Source |
|---|---|---|
| A1 | A release build launched on a clean Mac with no checkout reaches **No Macs yet**, not **Choose the emulator**. | [#2529](https://github.com/khawkins98/NewSheep/issues/2529) acceptance, bullet 1 ([#2597](https://github.com/khawkins98/NewSheep/issues/2597)) |
| A2 | Selecting an unrecognised `SheepShaver` shows the **Unverified** warning before launch. | [#2597](https://github.com/khawkins98/NewSheep/issues/2597) |
| C1 | The same RC zip arrives via a browser, the app carries `com.apple.quarantine`, and the Finder open follows the expected Gatekeeper path for its signing mode. | [#2597](https://github.com/khawkins98/NewSheep/issues/2597), UNMEASURED |
| C2 | On that Mac it creates a Mac from the 9.2.2 installer and boots it to the Finder, using only what is inside the app (engine, dylibs, native launcher, `unar`). | [#2597](https://github.com/khawkins98/NewSheep/issues/2597) status, UNMEASURED |
| Q1 | A browser-quarantined engine selected as an override offers **Clear Quarantine** in Settings. | [#2597](https://github.com/khawkins98/NewSheep/issues/2597), UNMEASURED |
| S1 | The bundled engine's SheepSSL works on that Mac: the setting offers **Automatic (default)**, **On**, and **Off**, `boot.log` shows `[SHEEPSSL] state=on`, and a classic browser loads an `https://` page through it, with no GnuTLS or other library from outside the app. | [#3757](https://github.com/khawkins98/NewSheep/issues/3757), UNMEASURED |
| G1 | A running Mac that has seen an older Guest Tools disc shows an update cue and can insert the newer disc. | Optional if an older disc can be staged ([#2597](https://github.com/khawkins98/NewSheep/issues/2597), [#3769](https://github.com/khawkins98/NewSheep/issues/3769), [#3796](https://github.com/khawkins98/NewSheep/issues/3796)), UNMEASURED |
| U1 | Upgrading an existing `v1.0.0-rc.4` install to `v1.0.0-rc.5` keeps the library (`vms.json`), native NVRAM (`nvram-state/`), and per-Mac `prefs` working without refusal. | Release compatibility check ([`PERSISTENT-FORMATS.md`](PERSISTENT-FORMATS.md)), UNMEASURED |
| U2 | A Mac suspended in `v1.0.0-rc.4` resumes in `v1.0.0-rc.5` with its open document intact. | Release compatibility check, UNMEASURED |
| F1 | **Force Stop** ends an emulator that has stopped responding, after about 15 seconds, and the Mac can start again. | RC4 hardening, UNMEASURED |
| F2 | A running Mac survives a SheepStation crash and can shut down from inside Mac OS. | RC4 hardening, UNMEASURED |
| W1 | The Settings window closes and reopens. | RC4 hardening, UNMEASURED |

A step that cannot be done is **UNMEASURED**. Report every row.

## 1. Release operator — prepare the candidate and record its identity

Before tagging, the release owner reviews the [optimization register](OPTIMIZATION-STATUS.md#release-review)
and records the default decisions in the release PR. Run this clean Mac test without experimental overrides.

For the public RC, start from a clean checkout of the exact **public** release tag after the
release owner has pushed it. Packaging checks the repository and tag anonymously and requires the
tag to match the app version (`1.0.0` for `v1.0.0-rc.5`). If the public tag or matching version
is missing, wait for the release owner. The packaging preflight checks that the tag exists. Verify
the checkout separately with the commands below. Record the public checkout SHA as the build
commit.

Install the [toolchain](../GETTING-STARTED.md#toolchain) and the
[release packaging prerequisites](../../SheepStation/DEVELOPMENT.md#release-app-with-a-built-in-engine).
The [release build script](../../SheepStation/tools/build-release.sh) needs hfsutils and either
running Docker for the Retro68 build or `NS_GUEST_TOOLS_LAUNCHER_DIR` pointing to the full cached
launcher directory. The Retro68 build also needs the pinned SheepStation-Apps bundle in its cache;
`python3 SheepShaver/tools/core/guest_apps.py path` checks for it and prints the build commands if
it is missing. From the repository root in that checkout:

```sh
tag=v1.0.0-rc.5
(
  set -eu
  git fetch origin "refs/tags/$tag:refs/tags/$tag"
  status=$(git status --porcelain)
  test -z "$status"
  head=$(git rev-parse HEAD)
  test "$head" = "$(git rev-parse "${tag}^{commit}")"
  printf 'Building %s at %s\n' "$tag" "$head"
  cd SheepStation
  pnpm install --frozen-lockfile
  env -u NS_SOURCE_OFFER_URL NS_RELEASE_TAG="$tag" pnpm build:release
)
```

Require `VERIFY PASS` for `src-tauri/target/release/bundle/release-app/SheepStation.app`.
`pnpm build:release` packages an ad-hoc signature. The public signing and notarisation decision
belongs to [#2548](https://github.com/khawkins98/NewSheep/issues/2548). Collect this evidence from
the **final** app after any release-owner signing and stapling. Check the bundle's GPL source
offer in `Licenses/README.txt` against the build tag and open the
[tagged public source](https://github.com/khawkins98/sheepstation/tree/v1.0.0-rc.5) while signed out
for the public RC. Check that the tag points to the recorded build commit.

```sh
cd src-tauri/target/release/bundle/release-app
git rev-parse HEAD
uname -m
sw_vers -productVersion
/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' SheepStation.app/Contents/Info.plist
/usr/libexec/PlistBuddy -c 'Print :LSMinimumSystemVersion' SheepStation.app/Contents/Info.plist
helper="SheepStation.app/Contents/Helpers/SheepStation Machine.app/Contents"
engine="$helper/MacOS/SheepShaver"
otool -l "$engine" "$helper"/Frameworks/*.dylib SheepStation.app/Contents/MacOS/SheepStation \
  SheepStation.app/Contents/MacOS/unar SheepStation.app/Contents/Frameworks/*.dylib | grep -E '^[^ ].*:$|minos'
codesign --verify --deep --strict --verbose=2 SheepStation.app
codesign -dv --verbose=4 SheepStation.app 2>&1
"$(git rev-parse --show-toplevel)/SheepShaver/tools/core/build-identity" "$engine"
shasum -a 256 "$engine"
cat SheepStation.app/Contents/Resources/Licenses/README.txt
zip="SheepStation-${tag}-macos-arm64.zip"
ditto -c -k --keepParent SheepStation.app "$zip"
shasum -a 256 "$zip"
```

Record the minimum macOS from the final plist. Report `Signature=adhoc` or the observed signing
authority and team. For Developer ID, record whether notarisation was accepted from the release
operator's receipt and whether the app carries a ticket (`xcrun stapler validate SheepStation.app`
on the build Mac). A Developer ID signature alone leaves notarisation unconfirmed, and an
unstapled app may still have an online ticket. Report unknown evidence as UNMEASURED.
[Apple's notarisation and stapling guide](https://developer.apple.com/documentation/security/customizing-the-notarization-workflow/)

Use `ditto` to keep the signed bundle intact. Hand the tester the
release or asset URL, tag, build SHA, bundled engine build ID and SHA-256, final zip SHA-256,
signing/notarisation evidence, minimum macOS, and a way to return the report (step 9).
If the zip is already staged, use its existing SHA-256 and exact bytes.

SheepSSL build checks ([#3757](https://github.com/khawkins98/NewSheep/issues/3757); paste the output too). `VERIFY PASS` already covers them; these
make the evidence visible:

```sh
grep -c 'NewSheep-Engine-Capability/sheepssl/2' "$engine"   # 1 or more
grep -c 'NewSheep-Engine-SheepSSL-Auto/on' "$engine"      # 1 or more for the RC
otool -L "$engine" | grep -Ei 'gnutls|nettle|hogweed|gmp|tasn1|libssl|libcrypto' \
  || echo "no SheepSSL or OpenSSL dylib linked by the engine"
nm -U -j "$engine" | grep -c '^_gnutls_'                     # static GnuTLS
ls SheepStation.app/Contents/Resources/Licenses/{gnutls-3.8.14,libtasn1-4.21.0,nettle-4.0,gmp-6.3.0,sheepssl}
cat "${SHEEPSSL_DEPS_ROOT:-$HOME/Library/Caches/SheepStation/sheepssl-deps}/release-macos-26.2/gnutls-3.8.14-p1/share/sheepssl-release.stamp"
ls "SheepStation-${tag}-sheepssl-sources.tar"      # attach this to the GitHub release beside the zip
```

The release stamp says whether the GnuTLS-stack tarballs were signature-checked
(`signatures=gpg-verified`) or checked by SHA-256 only (`checksum-only`); report which.

## 2. Test Mac — download the zip in a browser

Download the exact RC asset in Safari (or another browser that applies quarantine) from the
[release page](https://github.com/khawkins98/sheepstation/releases/tag/v1.0.0-rc.5) once published.
Before publication, only testers signed in with push access to the release repository can use
a GitHub draft. For other testers, the release operator supplies an authorised browser download
link to the same zip, for example on a temporary HTTPS file host. Compare its SHA-256 with step 1.
[GitHub draft release access](https://docs.github.com/en/rest/releases/releases#list-releases)

Record the asset URL, browser and version. In Safari, turn off **Open “safe” files after
downloading** so you can check the zip before extraction.

```sh
zip="$HOME/Downloads/SheepStation-v1.0.0-rc.5-macos-arm64.zip"
shasum -a 256 "$zip"
xattr -p com.apple.quarantine "$zip"
```

Use the actual saved filename if it differs. Require the operator's SHA-256 and a quarantine
value written by the browser. A mismatch or missing quarantine means stop and get a verified
browser download before scoring C1. For a private rehearsal, a browser download from an
authorised private draft or temporary build-host HTTP link works. AirDrop, direct file copies
and manually added quarantine are outside [#2597](https://github.com/khawkins98/NewSheep/issues/2597)'s browser witness.

Copy the 9.2.2 installer image to the test Mac by any method; its quarantine does not matter.
Check it there with `md5 -q /path/to/installer.iso` against the MD5 in
[INSTALLER-MEDIA.md](../INSTALLER-MEDIA.md#the-accepted-image).

## 3. Test Mac: confirm it is clean

"Clean" means: no Homebrew, no Xcode or Command Line Tools, no NewSheep checkout, no
`SheepShaver` anywhere a launcher would find one, and no SheepStation state from an earlier run.
Homebrew and the Command Line Tools are machine-wide, so a new user account on a Mac that has
them is **not** clean. Run in Terminal, before unzipping the app:

```sh
sw_vers -productVersion; uname -m        # >= the LSMinimumSystemVersion from step 1; arm64
which brew python3 SheepShaver           # expect: brew and SheepShaver not found; python3 -> /usr/bin/python3
ls -d /opt/homebrew /usr/local/Homebrew  # expect: both "No such file or directory"
xcode-select -p                          # expect: an error (no developer directory)
ls /opt/homebrew/bin/SheepShaver /usr/local/bin/SheepShaver   # expect: both missing
mdfind -name SheepShaver                 # expect: nothing (no checkout, no other build)
ls ~/Library/Application\ Support/SheepStation ~/Library/WebKit/com.allaboutken.sheepstation  # expect: both missing
```

`/usr/bin/python3` on a Mac without the Command Line Tools is a stub: running
`/usr/bin/python3 --version` offers to install the tools instead of printing a version. Seeing
that offer confirms the Mac is clean; dismiss it without installing. If it prints
`Python 3.9.x`, the Command Line Tools are installed and the Mac is not clean for this test
(record it and either remove them or report the run as "CLT present").

## 4. Install and first open (C1)

1. Unzip if Safari did not already (double-click the zip in Finder). Before moving the app, check
   the flag: `xattr -p com.apple.quarantine ~/Downloads/SheepStation.app` must print a value.
   **No value: stop, the transfer did not quarantine it; C1 is UNMEASURED.**
2. In Finder, drag `SheepStation.app` to **Applications**. Moving it in Finder also avoids App
   Translocation (running from a randomised read-only copy).
3. Double-click it in Applications with Gatekeeper at its normal settings. Record whether it
   opens, all prompt wording, the buttons offered, and what you clicked. Capture the dialog
   window if one appears. Use the evidence from step 1 to interpret what you see.

   - **Ad-hoc.** Expect a verification refusal on first open, such as **“SheepStation.app”
     Not Opened**. For the expected verification warning on the verified RC, dismiss it with
     **Done** and go to **System Settings → Privacy & Security → Open Anyway**. Record the
     exact wording of the second prompt, or record that none appeared. Confirm and
     authenticate if asked.
   - **Developer ID with accepted notarisation.** Expect Finder to open the app without a
     Gatekeeper refusal or a Privacy & Security override. macOS may ask for ordinary
     confirmation that you want to open a downloaded app. Record any such prompt verbatim so
     the release owner can assess it against [#2548](https://github.com/khawkins98/NewSheep/issues/2548).
   - **Developer ID without confirmed notarisation.** Record whether Gatekeeper refuses it or
     offers **Open Anyway**, along with the networking and ticket status. Use an override for
     a verification refusal only if the release operator confirms it is the documented path
     for this candidate. Report unconfirmed signing or notarisation evidence as UNMEASURED.

   Treat a damage or malware warning as a failure and stop. Keep the download's attributes
   intact through C2 and leave **Clear Quarantine** for Q1.
   [Apple's Gatekeeper and Open Anyway guidance](https://support.apple.com/en-us/102445)

PASS for C1 requires the matching browser-quarantined download, the Finder move, and a
successful open through the path expected for the recorded signing mode. An unexpected block
or a required workaround outside that path is FAIL. Record what you observed even if you
cannot complete the check.

## 5. Expected screens (A1)

In order, from the first open:

1. The library shows **No Macs yet** ("Click New Mac to set up Mac OS 9.2.2."), with **New Mac…**
   enabled. **FAIL if it shows Choose the emulator** (the engine was not found in the bundle).
   Screenshot.
2. **SheepStation → Settings…** (Cmd-,), section **Emulator engine**:
   - the **SheepShaver** path is `/Applications/SheepStation.app/Contents/Helpers/SheepStation Machine.app/Contents/MacOS/SheepShaver`
     (a path under `AppTranslocation` means step 4.2 was skipped);
   - the badge reads **Built in** (not **Unverified** or **Missing**);
   - the line under it reads "Using the SheepShaver engine built into SheepStation.";
   - no engine warning; **Use Built-in Engine** is not offered (nothing replaced the built-in one).

   Also record whether a **Clear Quarantine** button appears. Do not click it yet: step 6 tests
   whether the Mac starts without it. Screenshot.
3. Close the Settings window with its red close button, reopen it with Cmd-, and close it again.

PASS for A1: screens 1 and 2 as above. PASS for W1: the window closed both times and reopened.

## 6. Create a Mac and boot to the Finder (C2)

1. Choose **New Mac…**. The wizard opens on **Select a Setup Method** with **Install Mac OS onto a
   new Mac** (Mac OS 9.2.2) already selected ([#2545](https://github.com/khawkins98/NewSheep/issues/2545)) and briefly shows "Checking that this computer
   is ready for Mac OS 9.2.2…". **Continue** becomes enabled. FAIL if the step shows an error
   callout instead (screenshot the detail text).
2. **Continue** → **Boot Media** (**Choose Your Mac OS Installer**). Pick the universal Mac OS
   9.2.2 installer image. The app reads and checks the ROM inside it. Screenshot the status line.
3. **Continue** → **Select a Mac Name**, then **Continue** → **Review Your Mac**. Check
   **Virtual Memory** reads "Follow Mac OS (default) · change later in Settings → Mac Memory"
   ([#3454](https://github.com/khawkins98/NewSheep/issues/3454)). Choose **Create & Start**.
4. The Mac's state changes to **Running**. Wait for the installer's Mac OS desktop with its menu
   bar (allow up to about 6 minutes). Screenshot the guest screen.
5. **Bundled `unar` & Exchange Disk staging (clean-Mac check, `#3534`):** verify Exchange Disk
   staging / transfer works in the UI (or run **Insert Software** on a `.sit`/`.hqx`/`.zip` archive
   so the bundled `Contents/MacOS/unar` and native HFS+ helpers run without Homebrew), and confirm
   `/Applications/SheepStation.app/Contents/MacOS/unar --version` succeeds cleanly with zero
   Command Line Tools prompts.

Throughout the test after the clean-host checks, **FAIL** the affected check if macOS offers to
install the command line developer tools.
That would mean something in the launch path called the `/usr/bin/python3` or `/usr/bin/git`
stub. RC4 launches the engine directly and bundles no Python or shell launcher, so nothing should.
Record the prompt and the step it appeared at.

PASS for C2 requires the installer Finder and `[READY]`, the source and build identity of the
running engine and the ROM, OS and VM witnesses in step 7, and successful bundled tool and
process checks without Command Line Tools prompts.

## 7. Evidence while the Mac runs

While the guest is at the desktop, choose **Actions → Show Files** for that Mac. Its `.sheepvm`
folder holds the evidence for the current run:

- `last_run.log`, a link to `logs/<timestamp>.log`, the emulator's log for the latest start. The
  app keeps the last 10 logs.
- `launch-receipt.json`, which names the emulator process and ROM. SheepStation deletes it when the
  Mac stops, so read it now.

Run `read -r VM` in Terminal and paste the full path of the `.sheepvm` folder, including spaces,
without shell quotes. Then:

```sh
BOOTLOG=$(readlink "$VM/last_run.log")
printf 'boot log: %s\n' "$BOOTLOG"
cat "$VM/launch-receipt.json"
EMU=$(plutil -extract emulatorPid raw "$VM/launch-receipt.json")
APP=$(plutil -extract launcherPid raw "$VM/launch-receipt.json")
ps -o pid,ppid,command -p "$EMU,$APP"
ps -axo pid,ppid,command | grep -F 'SheepStation.app/Contents' | grep -v grep
shasum -a 256 "/Applications/SheepStation.app/Contents/Helpers/SheepStation Machine.app/Contents/MacOS/SheepShaver"
```

Require all of these:

- `BOOTLOG` is an absolute path in this Mac's `logs` folder.
- In the receipt, `emulatorPath` is the built-in engine selected in step 5 and `romFamily` is `v02.28`.
- `emulatorPid` is the running SheepShaver process, and its parent is `launcherPid`, the running
  `/Applications/SheepStation.app/Contents/MacOS/SheepStation`.
- The process list shows no `python3`, `bash` or other wrapper from inside the app.

The receipt has no build ID. Identify the engine by its file: the SHA-256 printed above must equal
the engine SHA-256 the operator recorded in step 1 beside its build ID. A confirmed mismatch fails
C2. Missing or unbound evidence leaves C2 UNMEASURED.

In the same shell, collect the loaded images and boot witnesses:

```sh
lsof -a -p "$EMU" -d txt
grep -E '^\[ARCHITECTURE\] architecture=|^\[SYSV\] osVersion=|^\[VM-STATE\] (policy|state|decision)=|^\[XLATE\] VM-SHADOW DECLINED|^\[READY\] desktop settled' "$BOOTLOG"
```

The engine's loaded images should include only the helper's executable, its bundled frameworks and
system libraries. Require a live listing.

Require the final `[ARCHITECTURE] architecture=coherent` line to name `rom=v02.28` and
`[SYSV] osVersion=0x0922`. For the installer boot, record `[VM-STATE] policy=guest-controlled`
and `[VM-STATE] state=guest-controlled`, then confirm the current log through
`[READY] desktop settled` has no `[XLATE] VM-SHADOW DECLINED` marker. This records the
installer arm with guest VM off. With Follow Mac OS, `vm=on` on the architecture line describes
the emulator regime. The VM-shadow marker witnesses that a guest actually started VM. For a
separate installed guest, report its own policy, state and whether it printed that marker.
Mark the VM evidence UNMEASURED if the state receipt is missing. A `state=forced-zero` receipt
or a contradictory witness fails the intended arm.
[ROM and VM witnesses](AGENT-CONTEXT.md#freshness-and-profiles)

Save the selected receipt fields above and copy `"$BOOTLOG"`
before you stop the Mac. **Help → Create Bug Report…** collects additional diagnostics.

### 7a. SheepSSL (S1)

With the Mac from step 6 shut down, use a guest with a working classic browser. If you need a
separate installed 9.2.2 guest to run the browser, record that guest's medium, ROM and VM state
with S1. Keep the original installer boot as the C2 witness.

1. **Mac Settings → Networking**: Networking is **Internet (NAT)**. **SheepSSL secure web (experimental)** must be
   enabled and offer **Automatic (default)**, **On**, and **Off**. Leave it on **Automatic (default)**
   for the RC and confirm **Automatic: currently on.** ([#3757](https://github.com/khawkins98/NewSheep/issues/3757), [#3788](https://github.com/khawkins98/NewSheep/issues/3788)). For an older private
   build whose Automatic default is off, record that and use **On** to rehearse the bridge check.
   Screenshot the setting and start the Mac.
2. After the desktop appears, repeat step 7's commands for this guest to set `VM`, `BOOTLOG` and
   `EMU` from its new run. `grep -m1 '^\[SHEEPSSL\] state=' "$BOOTLOG"` must print
   `[SHEEPSSL] state=on` with its details. Record the whole line. `state=off` or no line is a FAIL.
3. With the Mac running and the optical drive empty, choose **Mac Settings → CD/DVD → Insert
   Guest Tools**. In the guest, open **Setup Guest Tools → Secure Web Certificate** and follow the
   prompts for Netscape Navigator 4.77 or Internet Explorer 5. If the disc cannot be used, open
   `http://10.0.2.2:4430/` in the guest browser for the certificate setup. Report which route
   you used and whether the bundled disc route passed, failed or remains UNMEASURED.
   [Secure websites (SheepSSL)](../../SheepShaver/docs/USER-HANDBOOK.md#secure-websites-sheepssl)
4. In Terminal, record the current log line count with `ssl_before=$(wc -l < "$BOOTLOG")`.
   In the guest, open `https://example.com/?sheepstation-rc`. If you've used that URL before,
   change the query value to avoid a cached response. Screenshot the result and record the
   browser and version. Inspect only the new lines:

   ```sh
   tail -n "+$((ssl_before + 1))" "$BOOTLOG" | grep -E '^\[SHEEPSSL\] conn='
   ```

   Require `upstream=verified host=example.com` and `outcome=relayed` with an HTTP success
   status and positive `bytes_to_guest` for the same `conn=` value. If the relay summary has
   not appeared, close the browser to finish the connection while leaving the guest running.
5. Collect the current `lsof -a -p "$EMU" -d txt` output. Require a live listing with the
   bundled engine and check that
   it contains no GnuTLS, Nettle, Hogweed, GMP or libtasn1 image. The stack is static inside
   `SheepShaver`.

PASS for S1 requires the expected setting, the current boot's `[SHEEPSSL] state=on`, a loaded
HTTPS page with matching relay evidence, and the live library listing. Record S1 as UNMEASURED
if you cannot stage a guest browser.

### 7b. Guest Tools update (G1, optional)

Run this after the clean-install and engine override checks, using a separate Mac profile in
SheepStation. If an authorised older Guest Tools build is available, insert its disc through
the older app while that guest runs so
the profile records its last-inserted disc and component versions. Shut down the guest and quit
the older app before returning to the RC. Start the same guest in the RC. In **Mac Settings →
CD/DVD**, look for **Update available:** with the current and last-inserted disc versions. If an
older disc is still in the running guest's drive, the cue should ask you to eject it. With an
empty drive, select **Insert Guest Tools** and verify that the newer disc appears on the guest
desktop and the update cue clears. Record the versions, cue, and insertion result.
[Guest Tools](../../SheepStation/README.md#guest-tools)

A fresh profile or an older image inserted as ordinary media provides no last-inserted Guest
Tools version. If you cannot stage a recognised older disc, record G1 as UNMEASURED.

For a Guest Tools wizard change, repeat Library **Shut Down** on two disposable
9.2.2 copies with no other apps open. Select only Finder Hibernate Menu and QuickTime
Webcam. Leave **Review** frontmost on one copy. On the other, run both installers
and leave the results window open with **Restart** and **Later** available.
Do not press Return in the wizard. Require the system shutdown confirmation,
the guest POWERDOWN acknowledgement in the boot log and a stopped Mac in both
runs. Only the second copy should report a new installation. A timeout followed
by process termination fails this check.

## 8. Engine override warning (A2) and Clear Quarantine (Q1)

The bundled engine leaves no upstream `SheepShaver` to test with on a clean Mac, so use any
executable that lacks the NewSheep marker:

```sh
mkdir -p ~/Desktop/not-newsheep && cp /bin/echo ~/Desktop/not-newsheep/SheepShaver
```

In **SheepStation → Settings…** (Cmd-,), section **Emulator engine**, click **Choose SheepShaver…**
and pick that file. Expect badge **Unverified**, a warning beginning "This SheepShaver is not a
recognisable SheepStation build." and ending "Use Built-in Engine switches back to the engine inside
SheepStation.", the same warning in a banner above the library, and a **Use Built-in Engine**
button. Click it: the badge returns to **Built in**. PASS for A2: the warning appeared before any
Mac was started.

For Q1, extract a second browser download of the same zip in a separate folder. Select its
`SheepStation.app/Contents/Helpers/SheepStation Machine.app/Contents/MacOS/SheepShaver` directly as the override (use **Go to Folder** in
the picker). First check that this exact binary prints a value for `xattr -p com.apple.quarantine`.
With the override selected and the guest stopped, expect **Clear Quarantine**. Click it, check
the selected binary with `xattr -p com.apple.quarantine` again (expect an attribute-not-found
error), verify the button disappears, then select
**Use Built-in Engine**. Record Q1 as UNMEASURED if the downloaded override lacks quarantine.

## 8a. Force Stop and app crash (F1, F2)

Use a disposable Mac that is running at the desktop with nothing unsaved. Set `VM`, `EMU` and `APP`
again with step 7's commands.

1. **F1.** Freeze the emulator with `kill -STOP "$EMU"`, so that it cannot respond to a normal stop
   request. In SheepStation choose **Force Stop** and confirm. Time how long the Mac takes to show as
   stopped: expect about 15 seconds. `ps -p "$EMU"` must then list no process. Start the Mac again
   and let any disk check finish. It must reach the Finder.
2. **F2.** Start the Mac, set the variables again and run `kill -KILL "$APP"` to imitate a
   SheepStation crash. Wait a minute. `ps -p "$EMU"` must still list the emulator, and the Mac's
   window must still respond to the mouse and keyboard. Choose **Special → Shut Down** in Mac OS,
   check that the emulator exits, then reopen SheepStation. The Mac must show as stopped and start
   normally.

## 8b. Upgrade from v1.0.0-rc.4 to v1.0.0-rc.5 (U1, U2)

Before resetting the test Mac for a fresh run, verify an in-place upgrade from the previous public
release (`v1.0.0-rc.4`) to the `v1.0.0-rc.5` candidate:

1. Start from a clean test Mac with `v1.0.0-rc.4` installed, create a Mac OS 9.2.2 Mac, boot it to
   the Finder desktop, then shut down the guest cleanly and quit
   SheepStation. Confirm `~/Library/Application Support/SheepStation/VMs/vms.json`, the Mac's
   `nvram-state/` directory, and its `prefs` file are present on disk.
2. Before upgrading, prepare two more disposable RC3 Macs with UnClassic and Hosted
   OpenGL Preview off.
   Save a document and a preference in each. Keep the startup resolution on one Mac,
   take a snapshot and shut it down. On the other, change resolution in Mac OS before
   choosing **Suspend & Close**. Record the startup and saved resolutions for each. Quit SheepStation and back up the test library. (Remember that RC3 saved sessions using the 8-bit USB mouse width; see step 5 before resuming.)
3. Replace `/Applications/SheepStation.app` with the `v1.0.0-rc.5` candidate (via Finder move from the
   extracted release zip) and open the new app.
4. Confirm the existing Mac appears in the library without damage warnings (`vms.json` loads, and if
   upgraded from an older schema, exact original bytes are retained under `.manifest-originals/`),
   start the Mac, and verify it boots to Finder cleanly with its native NVRAM (`nvram-state/`) and
   saved `prefs` intact (including remembered PRAM settings and display/memory choices).
5. Restore the RC3 snapshot, and before resuming the Mac suspended in RC3, switch **Mac Settings → Mouse & Keyboard → USB Mouse Movement** to **8-bit (compatibility)** (`usbmouse16bit=false`) if needed (or record the exact compatibility refusal message if attempted with the stock RC4 16-bit default). Choose **Resume** on the Mac suspended in RC3. Check the saved
   document and preference in each. If either is refused, record the exact message and check that
   the saved session is still listed and that the Mac did not cold boot in its place. Verify that
   Finder draws at the saved resolution and accepts typing in SimpleText. Repeat suspend and resume, then attach a disposable writable
   Work Disk and save a file to it. Record these outcomes separately from the cold boot.
6. On a Mac with a Guest Tools 13 receipt from RC3, insert the candidate disc and open
   Setup Guest Tools. Verify the v13 to v15 prompt. Complete a routine upgrade and
   check that Hosted OpenGL Preview stays off, Apple's OpenGLLibrary is unchanged and
   **SheepStation Agent** is unchecked.
   Reopen Setup Guest Tools and check that it does not offer a v15 to v15 update.
   Clear all selections, choose Guest System Report alone and review the selection.
   Create the report, choose Done and check the Desktop file. The wizard can show
   **Unconfirmed** because this utility does not send its result to the wizard.

PASS for U1 requires `vms.json`, `nvram-state/`, and `prefs` to load and boot cleanly on `v1.0.0-rc.5` with
no data loss or format refusal. PASS for U2 requires the RC4 suspended Mac to resume to a usable
Finder with its document intact; a clear refusal that keeps the saved session is a finding to
report, not a pass. If no `v1.0.0-rc.4` build is staged, record U1 and U2 as UNMEASURED.

## 9. Reporting

Send the report to the release operator through the contact supplied with the artifact or post it on
the [public SheepStation issue tracker](https://github.com/khawkins98/sheepstation/issues) using
**New issue** while signed into GitHub. If the public tracker is unavailable or you lack a GitHub
account, return the report to the operator. File a separate public issue for each reproducible
failure and link the public run report if available. Maintainers with private archive access
can record the outcome or public issue URL separately in
[#2597](https://github.com/khawkins98/NewSheep/issues/2597).

Include the release URL, shareable asset URL, tag, build commit, engine build ID, source-offer URL
and tag, zip SHA-256, signing mode, notarisation and ticket evidence, browser, test Mac model,
macOS version and step 3 output. Include the quarantine readings, prompt wording,
PASS/FAIL/UNMEASURED for every row in the table above, window-only screenshots, and the step 7
receipt fields, process output and boot log. Name the ROM, effective VM state and medium for each
boot. Include the SheepSSL relay evidence, certificate route and any Guest Tools versions tested.
Before posting, review logs and screenshots for private paths and personal data. Share excerpts
with sensitive data removed and keep private download links and unredacted diagnostics off the
public tracker.

For a local Optional Apps check, boot an installed disposable Mac with Shared Folders disconnected
and an empty optical drive. Verify the approved disc digest before using the Guest Services picker.
Close unrelated guest windows before copying anything from the disc in Finder. Verify the source
selection and a clear Desktop destination from a window capture, then wait for the copy to appear
before opening it. When a synthetic click misses, short Finder key presses followed by a fresh
capture help confirm focus. Pace text entry and check short chunks before sending more.

If Shut Down stalls, keep that run's log and check it for the guest's `POWERDOWN acknowledged`
line. Capture the final guest window. The app's own `[SHUTDOWN] host request sent` line goes to its
standard error, so it is visible only when the app was started from Terminal. Repeat with Finder active
and the same disc still mounted to test whether insertion alone reproduces the stall. After a
normal stop with the disc still mounted, check that the Library reports an empty optical drive.

To repeat a run on the same Mac, quit the app and remove `/Applications/SheepStation.app`,
`~/Library/Application Support/SheepStation` and `~/Library/WebKit/com.allaboutken.sheepstation`; then
`find ~/Library -maxdepth 3 -iname '*sheepstation*'` should print nothing.

## Known limits of the release app

- **arm64 only.** An Intel Mac is out of scope.
- **Minimum macOS** is the `LSMinimumSystemVersion` recorded in step 1. Use a test Mac running
  that version or later.
- **Graphics and VM:** a new RC4 candidate Mac starts with SheepStation Display, Hosted OpenGL
  Preview off and Virtual
  Memory set to Follow Mac OS ([#3451](https://github.com/khawkins98/NewSheep/issues/3451)). The C2 installer CD arm runs with guest VM off. An
  installed guest used for S1 may start VM, so report its separate witnesses.
- **Networking:** the default `slirp` needs nothing on the host; VDE networking still needs a
  `vde_switch` from Homebrew, so do not select it on a clean Mac.
- **Scope:** this plan boots the installer CD to its desktop, as the build-host check did. It
  does not run the Mac OS installer or restart from the new system disk; the golden journey
  (`tools/gates.sh golden`) covers that on a development host.

## Appendix: historical ad-hoc alpha simulation on the build Mac

This describes the October alpha, which still bundled Python. RC4 does not.

The ad-hoc alpha was simulated on the build Mac on 2026-10-21 ([#2529](https://github.com/khawkins98/NewSheep/issues/2529); evidence in
`/Users/Shared/macemu/dumps/i2529-clean-sim-20261021/`). Use this procedure as a private
rehearsal if needed. Label it SIMULATED and leave the public RC rows UNMEASURED.

1. **Download.** Copy the zip outside the checkout, then mark it the way Safari does:
   `xattr -w com.apple.quarantine "0081;$(printf %x $(date +%s));Safari;$(uuidgen)" SheepStation.zip`.
   Both `ditto -x -k` and Archive Utility then put the flag on every file in the app. Check with
   `spctl --assess --type execute -vv` (expect `rejected`) and `syspolicy_check distribution`
   (expect "Adhoc Signed App" and "Notary Ticket Missing").
2. **Gatekeeper.** `open` on the quarantined copy shows the real dialog on the build Mac's screen,
   and **Open Anyway** is a real user action. A shell `mv` is not a Finder move: the approved
   app then runs from `AppTranslocation`. Clear the flag (`xattr -dr`) on test copies afterwards,
   so later launches do not raise the dialog again.
3. **Clean environment.** Run `open` itself under `env -i PATH=/usr/bin:/bin:/usr/sbin:/sbin
   HOME=<empty dir>`, and pass `--env HOME=<empty dir> --env DEVELOPER_DIR=/nonexistent`.
   `open --env` adds variables but passes the caller's own environment through, so a plain
   `open` from a developer shell hands the app Homebrew's `PATH`. Check with
   `ps eww -o command= -p <pid>`.
4. **What the empty HOME does not isolate.** The app's library and caches follow `$HOME`, but
   WebKit does not: its website data and caches still go to the real
   `~/Library/WebKit/com.allaboutken.sheepstation` and `~/Library/Caches/com.allaboutken.sheepstation`, and Metal
   caches go under `$TMPDIR`.
5. **No Command Line Tools.** `DEVELOPER_DIR=/nonexistent` makes `xcode-select -p` print a
   missing directory (exit 0), which the [#2556](https://github.com/khawkins98/NewSheep/issues/2556) check treats as no tools. It does **not** turn
   `/usr/bin/git` into the no-tools stub: `git` and `python3` fail with "xcrun: error: missing
   DEVELOPER_DIR path" and no install dialog appears. So the prompt itself cannot be observed
   here. To catch a call that would hit a stub, put a directory of logging shims, one per
   `/usr/bin` tool that links `libxcselect` (except `xcode-select`), between the bundled Python
   and `/usr/bin` on `PATH`, and read the log after the boot.
6. **Create and boot without the GUI.** The release binary's `--acceptance create|launch
   --library <dir>` runs the same create and launch code as the wizard, but refuses the default
   library and skips the WebView, the wizard and the file picker. Use it inside
   `ns-boot-lock.sh shared` with load recorded (HOW-WE-WORK "Boots"). The screens of step 5 can be
   captured with `screencapture -l <window id>` after a LaunchServices launch.
