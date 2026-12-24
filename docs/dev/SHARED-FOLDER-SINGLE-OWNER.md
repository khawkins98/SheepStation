# Shared Folder single-driver mode

The standalone engine keeps `NS_EXTFS_SINGLE_DISK_OWNER` **off by default**. The
SheepStation app turns it on again for eligible Macs since #38 (see
[App launch policy](#app-launch-policy)); it was off after rc.1 testing (#33) because
the owner then needed unit 62, which the CD driver holds on app-managed Macs. Its
target is the supported NewWorld v02.28 ROM with detected Mac OS 9.2.2, a configured
shared folder, the existing supplementary classic driver already armed, and the
unit-62 policy enabled. Other configurations keep their existing paths. An unresolved
system version waits before either installer publishes.

## Where the owner sits (#38)

ExtFS labels its Unix drive-queue element with a driver refnum (`AddDrive` in
`shared/extfs.cpp`). That label was always `DiskRefNum` (-63, unit 62), whatever owned
unit 62, so the first single-owner design had to install at unit 62: it was the only
place where label and driver agreed. On app-managed Macs the ATAPI CD device is
attached and Apple's `.AppleCD` holds unit 62, so that owner refused and Unix never
mounted.

The owner now takes a **free** unit chosen by the classic picker
(`ns_disk_classic_pick_refnum`, which skips unit 62 and searches down from the top of
the unit table). The chosen refnum is recorded in the owner record, and every owner
check (unit-table slot reads, the DCE's `dCtlRefNum`, the registered-volume match,
Open's resolved refnum and status re-verification) uses that recorded refnum. A record
naming -63 or no unit never matches. ExtFS reads `ExtFSUnixDriveRefNum()`: for a
VERIFIED owner (re-checked at the moment of labelling) it returns the owner's refnum,
so Unix's label names a live `.Disk`; in every other case, including OldWorld, New
Classic and the classic NewWorld path, it returns -63 as before. Unit 62 is never
touched by the owner, so the #1650 empty-backend `.Disk` and New Classic's boot
`.Disk` keep their unit-62 behaviour.

## Install and publication

The candidate installs one `.Disk` driver at its chosen unit before mounting Unix. It
checks the slot is still free after allocation, checks trap results and pointer spans,
then requires Open to resolve `.Disk` to the chosen refnum, the same handle/DCE/stub,
and real drive-queue entries for every retained or startup backend carrying that
refnum. Existing host handles and protection remain in place across Restart; their
guest registration is rebuilt.

Unix waits until a later independent idle call and the verified owner is checked
again before publication. A nested idle cannot publish or install again. ExtFS still
uses the guest's AddDrive, InstallFS and PBVolumeMount calls. The post-mount observer
requires Unix's actual drive, the owner's refnum and the ExtFS filesystem ID in both
the VCB and drive queue; a Unix element still labelled -63 while the owner sits
elsewhere is not accepted. The Work observer uses its backend path and actual drive,
because Unix and Work share the owner's refnum and queue order cannot distinguish
them. A reset invalidates the owner record; an old trap return cannot publish a new
generation's success.

## Fallback

Users keep the Shared Folder when the owner cannot be installed:

- **Refused before any guest mutation** (no free unit, unreadable unit table, picked
  unit not free, backends not fresh, the startup image cannot be attached or its
  retained registration is incompatible): the owner record becomes `FALLBACK`, the
  status accessor reports OFF for the rest of the generation, and the classic path runs
  in the same call. ExtFS publishes Unix with the classic -63 label, the classic Work
  installer runs (and reports its own outcome), and runtime volume requests follow the
  classic rules. Nothing was mutated, so this is the state single-owner-off would see.
  An explicit opt-in outside the supported scope was already the classic path; it is
  now named once per generation (`reason=unsupported-scope`).
- **Failure after guest mutation** (an allocation, install, lock, Open or identity
  check failed once a trap had run): the owner latches `FAILED` as before. There is no
  retry, no second driver at another slot, the half-checked DCE is left in place (no
  `_DrvrRemove`), Work is not served by this owner, and runtime volume requests are
  refused. **Unix is no longer withheld**: it is published on the classic path with
  the classic -63 label. The old withholding existed because the owner sat *at* unit
  62, so the -63 label would have routed to the half-checked DCE. The owner now sits at
  a unit that is never 62, and the label only moves for a VERIFIED owner, so -63 names
  exactly what it names with single-owner off (empty, `.AppleCD`, or a #1650 `.Disk`).
  Because Unix then carries -63, the #1650 unit-62 decision runs as it does on the
  classic path, so an empty unit 62 gets the #2298 `[$0]` hand-back before Shut Down's
  `.EDisk` walk; it never runs the #1650 install or probes for a failed owner. This
  does not establish that the classic-path state is safe; it is the shipped classic
  path's state, which that path also accepts after its own install failure.

## Receipts and checks

Receipts use `[EXTFS-SINGLE-OWNER]`: `INSTALLING`, `owner unit chosen refnum=R`,
`VERIFIED` or `FAILED` with a generation number and refnum, `FALLBACK classic
reason=<...>` (pre-mutation reasons above, `unsupported-scope`, or
`owner-failed-after-install` when Unix is published after a post-mutation failure),
`RESET`, and `Unix PUBLISHED drive=D refnum=R`. ExtFS adds `[EXTFS] Unix drive-queue
label refnum=R (single-owner unit)` when the label is not -63. A verified owner is a
registration witness, not proof of Finder health, file contents or powerdown.
No unknown Disk Control/Status responses are changed. No guest queue is edited by
these observers. No new census is armed; an absent census is unmeasured. The existing
`NS_M18_DISK_CLASSIC_EXTFS_PROBE=1` runs only after Unix publication with the short
`single-owner` tag (29-byte leaf name). The old unit-62 probe flag is bypassed in
this candidate, because that installer must never run a second time.

Offline checks run with `make -C SheepShaver test-extfs-unit62-state` and
`python3 SheepShaver/tools/tests/test_shared_disk_owner.py`. The latter compiles the actual
production picker, installer, status/reset/tick, complete idle service and queue
observers against bounded synthetic RAM and documented trap results. It covers unit 62
occupied by another driver (owner installs at a free unit, Unix labelled with it, unit
62 untouched), no free unit and the other pre-mutation refusals (fallback, Unix still
published with -63), a post-mutation owner failure (Unix published with -63, no retry,
and the #1650 decision returning `[$0]` to the reseed when unit 62 is empty),
observers accepting the owner's refnum and rejecting -63 when the owner is elsewhere,
both queue orders, partial backend registration, invalid spans, unsupported-scope
routes, nested calls and resets inside allocation/install/lock/Open/mount traps. Source
mutation checks prove that removing the recorded-refnum status check, the label move,
the picker's unit-62 skip, the FALLBACK (versus FAILED) choice, or the failed-owner
`[$0]` hand-back is caught. These
checks do not establish that a real ROM accepts the candidate's trap order, that
`.AppleCD` coexists with the owner at runtime, or that the Finder-quit control
improves; those need live boots.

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
ordinary default still showed Finder quitting before input in trial N. All of these
trials predate #38: they ran the owner at unit 62 with no CD drive attached. Live
acceptance of the free-unit owner, and of the default-on app path with the CD drive
attached, remains to be verified.

Trap checks follow Apple's [Memory Manager, pp. 2-36--2-38](https://developer.apple.com/library/archive/documentation/mac/pdf/Memory/Memory_Manager.pdf#page=34)
and [Device Manager, pp. 1-57 and 1-84--1-85](https://developer.apple.com/library/archive/documentation/mac/pdf/Devices/Device_Manager.pdf#page=82):
NewPtr variants and DriverInstallReserveMem return a result word in D0, while
successful Open also supplies the PB refnum. Only the signed low word is tested;
nonzero upper words are valid and covered. The DCE must span through its refnum,
retain the read/write/control/status and lock capabilities, remain open, use a
direct driver pointer and name the owner's chosen refnum. The periodic-action and active bits may change.
The low reserved flag bits are not treated as an ownership contract.

## App launch policy

**Default on again since #38.** `SINGLE_DISK_OWNER_APP_DEFAULT` in
`SheepStation/src-tauri/src/main.rs` is `true`. It was `false` from rc.1 testing (#33):
on an installed 9.2.2 Mac launched by the app the ATAPI CD device is attached, Mac OS
loads `.AppleCD` at unit 62, and the old unit-62 owner refused, so Unix never mounted
while the classic free-slot path worked. The owner no longer needs unit 62 and falls
back to the classic path when it cannot install (see [Fallback](#fallback)).
**Live golden verification of the default-on path with the CD drive attached is
pending**, as is the planned comparison of the Finder-quit control (old versus new,
several runs each, CD attached). The earlier single-owner trials that showed no
Finder quit had no CD drive attached.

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
parent values instead of mutating the test process environment, and pin the default
on their own thread so they do not depend on the shipped value.
`single_owner_default_is_on_and_explicit_values_are_honoured` reads the real shipped
value and checks that explicit and inherited `0` still opt out, explicit `1` opts in,
and a default pinned off generates nothing. They cover
connection changes, empty and startup Work, opt-out precedence (including empty
overrides and inherited policy fallthrough), contradictory policies, and
excluded launch paths. Missing/empty historical targets retain the existing
9.2.2-only compatibility contract; malformed and explicit 9.2.1 targets remain
excluded. This does not infer the installed OS from the ROM or Mac name: the
engine still requires the actual guest `SYSV` 9.2.2 guard. Live default-path
GUI/Restart acceptance is to be verified on the rebuilt app.
