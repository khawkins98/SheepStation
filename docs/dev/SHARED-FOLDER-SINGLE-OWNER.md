# Shared Folder single-driver mode

The standalone engine keeps `NS_EXTFS_SINGLE_DISK_OWNER` **off by default**, and
since #33 so does the SheepStation app (see [App launch policy](#app-launch-policy)):
on app-managed Macs the CD driver holds unit 62, so the candidate cannot install
there. The app's eligibility rules for qualified installed native-separate Coherent
9.2.2/v02.28 shared-folder boots are kept for when the default returns (#38). Its target is
the supported NewWorld v02.28 ROM with detected
Mac OS 9.2.2, a configured shared folder, the existing supplementary classic driver
already armed, and the unit-62 policy enabled. Other configurations keep their
existing paths. An unresolved system version waits before either installer publishes.

The candidate installs one `.Disk` driver at unit 62 before mounting Unix. It checks
the free slot again after allocation, checks trap results and pointer spans, then
requires the opened refnum -63, the same handle/DCE/stub, and real drive-queue entries
for every retained or startup backend. Any partial failure stops this generation;
it does not retry or select another driver slot. Existing host handles and protection
remain in place across Restart; their guest registration is rebuilt.

Unix waits until a later independent idle call and the verified owner is checked
again before publication. A nested idle cannot publish or install again. ExtFS still
uses the guest's AddDrive, InstallFS and PBVolumeMount calls. The post-mount observer
requires Unix's actual drive, -63 and filesystem ID in both the VCB and drive queue.
The Work observer uses its backend path and actual drive, because Unix and Work now
share -63 and queue order cannot distinguish them. A reset invalidates the owner
record; an old trap return cannot publish a new generation's success.

Receipts use `[EXTFS-SINGLE-OWNER]`: `INSTALLING`, `VERIFIED` or `FAILED` with a
generation number, `RESET`, and `Unix PUBLISHED` with the actual drive. A verified
owner is a registration witness, not proof of Finder health, file contents or powerdown.
No unknown Disk Control/Status responses are changed. No guest queue is edited by
these observers. No new census is armed; an absent census is unmeasured. The existing
`NS_M18_DISK_CLASSIC_EXTFS_PROBE=1` runs only after Unix publication with the short
`single-owner` tag (29-byte leaf name). The old unit-62 probe flag is bypassed in
this candidate, because that installer must never run a second time.

Offline checks run with `make -C SheepShaver test-extfs-unit62-state` and
`python3 SheepShaver/tools/test_shared_disk_owner.py`. The latter compiles the actual
production installer, status/reset/tick, complete idle service and queue observers
against bounded synthetic RAM and documented trap results. It covers both queue
orders sharing -63, partial backend registration, invalid spans, unsupported-scope
routes, nested calls and resets inside allocation/install/lock/Open/mount traps. These checks do
not establish that a real ROM accepts the candidate's trap order.

Before enabling this path, use fresh owned copies of an installed 9.2.2 medium with
the exact v02.28 ROM. Compare candidate off/on with empty, startup-backed and runtime
Work. Verify separate exact file payloads, guest reopen, same-process Restart with
fresh registration, ordinary app interaction, and authentic guest powerdown. Run the
applicable emulator and product gates after independent review. The
[first private trials](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md#first-single-driver-prototype-trials)
passed file checks and authentic power-off with empty, startup-backed and runtime
Work. Their standalone configuration and switch-off Finder-quit control are
recorded there. The later
[packaged-app trials](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md#packaged-app-fresh-journey-h-and-informed-input-check-i)
showed both volumes, read the host seed and shut down normally. Informed recovery
saved and reopened a Work document after same-process Restart, with fresh driver
registration. Those earlier trials did not establish Shared Folder persistence.
The later [deletion guard](EXTFS-DELETE-OPEN-GUARD.md) passed private GUI
Save/close/reopen, Restart/readback and normal Power with exact host bytes. The
[controlled VM-on oracle](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md#controlled-fork-deletion-on-work-and-unix)
also passed seven fork-deletion cases on each of Unix and startup Work. The
guest-saved VM-off arm subsequently passed the same 14 cases. The corrected BF5
ordinary default still showed Finder quitting before input in trial N. Live
default-path acceptance on the rebuilt app remains to be verified.

Trap checks follow Apple's [Memory Manager, pp. 2-36--2-38](https://developer.apple.com/library/archive/documentation/mac/pdf/Memory/Memory_Manager.pdf#page=34)
and [Device Manager, pp. 1-57 and 1-84--1-85](https://developer.apple.com/library/archive/documentation/mac/pdf/Devices/Device_Manager.pdf#page=82):
NewPtr variants and DriverInstallReserveMem return a result word in D0, while
successful Open also supplies the PB refnum. Only the signed low word is tested;
nonzero upper words are valid and covered. The DCE must span through its refnum,
retain the read/write/control/status and lock capabilities, remain open, use a
direct driver pointer and name -63. The periodic-action and active bits may change.
The low reserved flag bits are not treated as an ownership contract.

## App launch policy

**Default off since rc.1 testing (#33).** On an installed 9.2.2 Mac launched by the app, the
ATAPI CD device is attached and Mac OS loads `.AppleCD`, which can occupy unit 62. The
single-owner install then refuses (`[EXTFS-SINGLE-OWNER] refused before install: ...
unit62-driver='.AppleCD'`) and the Unix volume never mounts, while the classic free-slot path
works. `SINGLE_DISK_OWNER_APP_DEFAULT` in `SheepStation/src-tauri/src/main.rs` is therefore
`false`: the eligibility rules below still decide when the app *would* opt in, and an explicit
or inherited `NS_EXTFS_SINGLE_DISK_OWNER=1` still opts in. Re-enable the default only once
single-owner copes with an occupied unit 62 (#38).

This is a trade, not a robustness gain. The classic path is the one whose switch-off
control showed a Finder quit notice in the first private trials, while single-owner
showed none; those single-owner trials had no CD drive attached, so unit 62 was free.
With the default off, app Macs mount Unix again but carry that intermittent Finder-quit
risk until #38 lands.

The SheepStation app launch path derives a boot-only value after resolving the
actual ROM and enforcing this Mac's prefs. When the default is enabled, it generates
`NS_EXTFS_SINGLE_DISK_OWNER=1` only for a Coherent, installed native-separate
Mac using the 9.2.2 target contract (including historical Macs with a missing or
empty optional target), with a resolved v02.28 ROM matching the final ROM
environment, exactly one active Shared Folder preference, and the existing
classic/unit-62 policies enabled. Startup Work and an empty Work backend use the
same path. Disconnecting Shared Folder removes the generated opt-in on the next
launch; reconnecting derives it again.

A supplied per-launch value wins over an inherited parent value, which wins over
the eligible app default. Explicit `0` and even an explicit empty value remain
opt-outs, and an empty per-launch `NS_M18_DISK_CLASSIC` or
`NS_EXTFS_DISK_UNIT62` value falls through to the inherited parent environment
that the child process receives. The winner appears once in the wrapper
arguments after `--`. The app does not generate this value for preflight,
installer, target-pending, source-only, combined-disk, New Classic, OldWorld, or
other ROM/declared OS paths. The standalone engine remains default-off, and any
explicit opt-in remains subject to the engine's own detected-OS and ownership
checks.

The seven `shared_owner_app_*` Rust tests in `SheepStation/src-tauri/src/main.rs`
inspect the actual production `Command` arguments and environment, with injected
parent values instead of mutating the test process environment. They cover
connection changes, empty and startup Work, opt-out precedence (including empty
overrides and inherited policy fallthrough), contradictory policies, and
excluded launch paths. Missing/empty historical targets retain the existing
9.2.2-only compatibility contract; malformed and explicit 9.2.1 targets remain
excluded. This does not infer the installed OS from the ROM or Mac name: the
engine still requires the actual guest `SYSV` 9.2.2 guard. Live default-path
GUI/Restart acceptance is to be verified on the rebuilt app.
