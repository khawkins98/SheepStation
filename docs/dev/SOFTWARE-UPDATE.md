# SheepStation Software Update

16 December 2026 · Research and staged proposal for Mac OS 9.2.2

**Decision proposed:** Start with a clearly named SheepStation updater on the existing Guest Tools disc. Let the original Apple control panel continue to own its preferences. Reuse its interaction pattern. Keep a working stock Mac, including the option to skip setup. No update service or automatic installation ships with this experiment.

## After Update Now

Mark R. Bell's [The Mac OS 9 Book, chapter 2, printed p. 62, figures 2.29 and 2.30](https://vintageapple.org/macbooks/pdf/Mac_OS_9__Book_2000.pdf#page=77) (Coriolis, 2000) shows the two windows. The first is a cancellable progress bar. The second offers checkboxes with a name, version and size. Selecting a row reveals a scrollable description. The user can install the selection or cancel. The figures stop before installation.

[Apple's instructions](https://savagetaylor.com/TIL/KB060504.html) describe matching Apple software on the current Mac and prompting for a restart when necessary. [Apple's log note](https://savagetaylor.com/til/KB031168.html) describes a dated history in Preferences. The [PowerBook G4 manual, p. 39](https://cdsassets.apple.com/live/6GJYWVAV/user/ma570_powerbookg4_15inchgigethernetgettingstarted.pdf#page=39) also explains selection, scheduling and automatic downloads.

### Evidence on 9.2.2

A read-only resource inventory on the stopped installed 9.2.2 test clone from the optical acceptance run found version 1.2 for the control panel, engine and scheduler. The scheduling preference was already off on that clone. A repeated inventory matched. These are static dialog bounds, in pixels, before any runtime sizing.

| Dialog | Size | Useful detail |
| --- | --- | --- |
| 3114 | 359 × 292 | Control 5005 asks before installing. The supplied launch image asks before downloading. Its version is unknown. |
| 3119 | 302 × 68 | Status, progress control and Cancel |
| 3120 | 369 × 404 | Selection at (10,90), 349 × 152. Details at (12,258), 345 × 98. Cancel and Install below. |
| 3121 | 507 × 298 | Explicit agreement and refusal |
| 3128 | 500 × 350 | Update log |

The private UpdateLab folder holds the original PDF, page render, cropped figures, launch image, checksums and offline inventory script. Keep third-party material outside git and release media.

### Can we reuse Apple's client?

No supported catalog override or third-party package path was established. The [scheduled update observations](../TESTING.md#phase-local-qualification-attempts) associate the engine with failed shutdowns. The network cause remains uncertain. Do not rely on that schedule to start setup.

Limit the next compatibility check to an isolated disposable guest, networking off. Observe manual check, cancel, log access and normal shutdown. Check documented settings for a supported alternate source. Only pursue client reuse if we can demonstrate a supported source, clear publisher identity, intact verification and clean cancellation with a controlled package. Otherwise stop there. Leave Apple domains, preferences, credentials and trust settings alone.

## First use

1. Reuse [Finish Installation and Guest Tools](../../SheepStation/README.md#guest-tools). Keep the existing opt-in and one offer per startup. Wait for Finder. If the drive is occupied, leave it alone. Retain manual insertion and a Finder launch path with AutoPlay off.
2. Open **SheepStation Software Update** locally. Check the disc and installed versions offline. Show a cancellable progress window only while work is pending. No fixed delay in production.
3. Present one list. Select a row to read why it matters, change a checkbox to include it. Show size, publisher, any restart and prerequisites. Give distinct outcomes for up to date, unavailable source and unknown installed state.
4. Ask before downloading anything missing and require an explicit Install action. Respect individual installer licenses. Cancel before installation changes nothing. Once a component starts, stop between components when safe. Preserve results for completed items.
5. Offer one restart when compatible installers permit it. Default to Later, report pending activation and verify after reboot. If an installer needs an earlier restart, resume remaining work only after reconfirmation. Never eject a replacement disc. Allow Update Again from the Apple menu after opt-in installation.

| Item | Policy |
| --- | --- |
| Guest Tools | Recommend relevant integrations. An explicit feature dependency should say which feature needs it. Keep certificate trust, networking, printing and shared folders opt-in. |
| Existing SheepStation apps | Offer only compatible upgrades. Send new app discovery to Depot. |
| AppleScript 1.8.3 and CarbonLib 1.6 family | Optional independent trials with user-provided original installers. Keep stock support. Verify exact version and loaded components after restart. No redistribution assumed. |

## Boundaries for implementation

- **Bootstrap.** The [Guest Tools manifest](../../SheepShaver/tools/guest-tools/guest-tools.json) lists actions and applications. A time zone action is not a versioned installation. The [host cue](../../SheepStation/src-tauri/src/guest_tools.rs) compares previously seen media. Insertion, launcher exit and a wizard result of Ran cannot establish installation.
- **Transport.** Start on one offline disc. A later host can fetch an approved catalog and cache verified bytes. Keep the trust anchor independent of the download. Reject mismatches before exposing media. [Depot](STATION-DISK.md#offering-a-software-disc) and Guest Tools contend for one drive. Finish the current disc's work and release it in Finder before a user-requested switch. Never require host folder access.
- **Selection.** Match stable product ID, compatible system and numeric release against a verified installed version. For several releases offer only the newest applicable upgrade. Prefer repair or inspect when files disagree with receipts. Never infer absence from an unreadable volume.
- **Results.** Keep a guest log with version, time and outcome per item. Record pending restart separately. Require a postcondition such as both application forks and a matching receipt, or an active extension version. Limit rollback claims to packages with a tested recovery path. Keep original vendor installers in charge of system files.

## Trials and exit criteria

| Step | Evidence so far | Next acceptance check |
| --- | --- | --- |
| 1. Selection | Preview ran on Platinum and Kaleidoscope Onyx. A revised build hides empty checkboxes on cancellation. | Support long descriptions and a scrolling catalog. Check the bottom row with other floating windows present. |
| 2. One real app | SheepPkg installed, upgraded and rolled back SheepMonitor separately. The offline check identified the correct offer on both disks. | Connect native selection to verified receipts and the existing installer. Repeat cancellation, retry and rollback from that window. |
| 3. First boot | Existing wizard has an opt-in launch path and restart summary. | Exercise skip, occupied drive, AutoPlay off, interrupted setup, repeat startup and verified activation with a single restart where possible. No duplicate prompts. |
| 4. Optional sources | No remote service or Apple package integration tested here. | Test offline cache, failed verification, missing media, license refusal and resumable partial success. Review distribution rights before any vendor delivery. |

## Guest follow-up, 16 December 2026

Four independent lab clones used SheepStation c3b9565f, profile newworld-native-product-v0228, ROM v02.28, installed 9.2.2, 256 MiB and guest-controlled VM on. The host built the emulator with make build-ss. Networking and sharing were disabled. All four shut down through Finder with authentic guest powerdown and exit 0. Sampled system error codes were limited to 0000 and ffff. The private UpdateLab/Trial report holds the images, hashes and offline checker.

**Visual trial.** At 640 × 480 the demo supported mouse selection, arrow keys, Space, Return, Escape and retry. The revised private SheepKit hides the checkbox controls while the list is empty. Onyx themed the buttons and checkboxes, while the custom details pane stayed white. The Kaleidoscope shareware notice obscured the bottom controls at 640 × 480. Switching the guest display to 1024 × 768 and moving the window clear allowed the mouse test. The preview still simulates installation.

**Package trial.** With Apps 90c2a62, the host loopback test rejected altered input. In two Platinum guests SheepPkg used writable copies of a test catalog with two SheepMonitor practice releases. The first upgraded from 1 to 2, refused a repeat install, showed 2 after reopening and rolled back to 1. The second cancelled during upgrade, kept 1, retried and launched SheepMonitor 2. After shutdown the active and displaced copies in both guests matched the corresponding package data and resource forks and complete receipts byte for byte.

**Next acceptance check.** The offline experiment offered 2 with 1 active and nothing with 2 active, ignoring displaced copies. It assumed both releases were compatible. The live SheepPkg catalog still lists both. Reproduce this decision inside the guest, including an explicit repair state for a mismatched receipt. Require a second scan after installation and after rollback before offering this during first boot. No Apple endpoint, automatic vendor installation or physical hardware was tested.

## Optional primary menu entry and release notes

A second private trial on 16 December used two isolated Platinum clones with the same profile and memory settings. In the first, clicking Apple's large Update Now icon produced a connection error offline. The smaller results icon in dialog 3120 is control 5006, procedure 325. Its application action remains unknown.

The SheepStation preview now uses original 16 and 32 pixel sheep artwork. The 32 pixel badge opens release notes for the highlighted release. A named button and Command-L provide the same action. Back to List and Escape preserve the selection. The tested scrollable text is local sample copy. For real deployments, include plain text tied to the exact approved release, accessible offline before selection or installation. Handle missing notes, wrapping, keyboard scrolling and localized text without requiring a browser.

**Verified on the second clone.** Renaming the original in Control Panels to Software Update (Apple) and placing the SheepStation demo there as Software Update routed Apple menu → Control Panels → Software Update to the demo. The renamed original remained launchable. Restoring the names and removing the demo from Control Panels returned the menu route to Apple. Both forks of the original control panel, scheduler and engine matched the base disk after shutdown. The schedule resource scpp 1756 matched too. Two preference resources, dloc and lchd, differed. Both guests shut down normally. This was a manual Finder experiment without reboot or automatic installation.

**Proposed installer behavior.** Default to side-by-side installation. Offer “Use SheepStation for Software Update” separately and identify SheepStation in the window and every prompt. For supported systems verify both apps are closed, the original is known and the fallback name is free. Stage and verify the replacement before changing names. Record file identities and original names in a recovery receipt. Refuse collisions, interrupted states without a valid receipt and unknown versions. Restore only owned, unchanged files. Keep Finder recovery possible if SheepStation cannot start. Test restarts, rebuilt desktop databases, aliases and interruption after each rename on clones before shipping.

**Automatic checks need their own choice.** The Apple scheduler and engine are separate extensions. A menu rename does not configure a SheepStation schedule. Do not take over Apple's network destinations or repurpose its existing consent. Offer an independent host check for approved SheepStation releases, with separate download and installation choices. Integrate with the [existing Apple schedule handling](../../SheepStation/src-tauri/src/software_update.rs) for eligible Macs. Preserve a record of prior user choices and avoid re-enabling a previously disabled schedule on removal. An offline, stock Mac must remain usable.
