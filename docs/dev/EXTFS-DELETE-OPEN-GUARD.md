# Refuse deletion while a shared file is open

This change makes ExtFS return `fBsyErr` (-47) when the guest tries to delete a
file whose data or resource fork is still open. The check runs before
`extfs_remove`, which can remove both the file and its metadata helpers.

The guard is integrated. The private BF5 package passed one GUI Save/close/reopen
and normal-shutdown case with exact stopped host bytes. The later private
`8f37d33e` package passed readback after Restart and the VM-on controlled fork
oracle described below. A later guest-saved VM-off arm also passed all 14
cases. Automatic app opt-in and the final combined-source gate remain pending.

## File Manager contract

Apple's [PBHDelete reference, File Manager p. 2-189](https://developer.apple.com/library/archive/documentation/mac/pdf/Files/File_Manager.pdf#page=185)
requires a file to be closed before deletion and specifies `fBsyErr` for an open
file. POSIX unlink allows an open handle to keep receiving writes after its path
is removed, so directly forwarding this guest request to unlink loses the path.

Apple's [TN1184](https://developer.apple.com/library/archive/technotes/tn/tn1184.html)
describes finding an FCB by volume and file number with `UTLocateFCB`. Apple's
[File System Manager SDK](https://ftpmirror.your.org/pub/misc/apple/ftp.apple.com/developer/Development_Kits/File_System_Manager.sit.hqx)
contains its API header, guide and implementation. The API takes VCB, nonzero file
number, an ignored name pointer, and two output pointers; selector 2 of `_FSMgr`
returns a Pascal word error.

The guide's page 3-27 says `fnfErr` but prints -38. Static inspection of the SDK's
FSM 1.2 selector-2 implementation resolved this conflict: no matching file and VCB
returns -43 (`fnfErr`); a match returns zero and sets both outputs. The guard
accepts **only -43**, with the initialized output slots still zero, as a negative
lookup. It refuses -38, -51 and all other errors. The later controlled 9.2.2
VM-on trial independently witnessed -43 before successful deletion of an
existing closed file; this result does not come from the offline trap model.
No SDK bytes or disassembly are included in this repository.

## Checks before host removal

The dispatched VCB must match the exact VCB recorded after successful
`UTAddNewVCB`, together with its real volume reference, drive and file-system ID.
A readable foreign VCB is insufficient: it could also return "not found".
Reset, successful matching unmount, exit and each new mount invalidate the old
binding epoch, including reuse of the same guest address.

### After a session restore

A restored Mac never runs the mount again, and the saved ExtFS record carries no
delete identity, so the binding starts empty and every delete was refused with
`paramErr` ([#170](https://github.com/khawkins98/NewSheep/issues/170)). The saved
format is deliberately unchanged: the loader requires an exact length, so a longer
record would stop earlier releases opening new sessions, and sessions saved before
the fix would still lack the identity. The loader also runs before the
low-memory alias and the CPU and MMU state are restored, so it can prove nothing itself. It clears the binding and arms a pending
adoption only when the restored volume is mounted.

The first delete after the restore, on the CPU thread inside the File Manager
call, walks the guest's VCB queue (`VCBQHdr.qHead`, low memory `0x358`) and adopts
the dispatched VCB only if all of these hold:

- host state: ExtFS is ready and mounted, its guest data block is set and the
  restored drive number is in 1..32767 (the loader takes both from the saved
  record without validation);
- the `UTLocateFCB` stub in that data block is byte-identical to the one this
  build installs. Restore accepts sessions saved by other builds. While the
  binding was empty the lookup never ran, so adoption is the step that first lets
  the host execute guest bytes at that address, and it must not do so on trust;
- the dispatched VCB is in the queue;
- it is the only queued VCB with the ExtFS file-system ID;
- its drive number equals the restored drive number;
- its volume reference is negative;
- the queue head and every entry walked have proven backing, and the queue ends
  within 128 entries. An unreadable entry, a cycle or a longer queue is refused,
  never skipped or truncated, because either could hide a second ExtFS VCB.

The queue head is read through the 68k low-memory view when the emulator has one,
the same read `disk.cpp`'s queue walkers use. With coherent low memory, the only
configured mode, that view and the translated guest address hold the same bytes.
This equivalence is read from source and is not measured on a live VM-on restore.

On success it logs `[EXTFS] delete identity adopted after restore ...`, opens a new
binding epoch before the delete captures it, and the delete continues through the
unchanged checks below. On failure the binding stays empty, the delete returns
`paramErr`, nothing is removed from the host, no `UTLocateFCB` call is made, and it
logs `[EXTFS] delete identity not rebuilt after restore reason=...`. Every later
delete repeats the complete proof until it holds; a one-shot would bring the
original failure back until remount, and a retry grants nothing a first attempt
could not. Only the failure log is limited, to attempts 1, 2, 4, 8 and so on.
Adoption never runs over a published binding, and reset, unmount, a fresh mount
and exit all drop the pending state.

What the proof establishes: at that moment the File Manager has exactly one ExtFS
volume queued, on the restored drive, and dispatched that VCB to ExtFS.

What it does not establish:

- that this VCB is the one the saved machine mounted. The saved record holds no
  VCB address or volume reference to compare, so the proof rests on the restored
  guest memory being the saved machine's memory.
- that the file is closed. That remains the separate `UTLocateFCB` lookup, whose
  result handling, completion marker and FCB checks are unchanged.
- anything about a later moment. An adopted binding is checked against the live
  VCB fields before and after the lookup like a mounted one, and reset, unmount,
  remount, exit and a further restore invalidate it.

A normal start never arms the adoption and never reads the VCB queue. The unit
fixture covers adoption, both forks open after adoption, every refusal above,
retry, invalidation and three mutation controls. The fixture starts from a
hand-built restored state. Its unmount check covers source wiring only. The
stub is compared only at adoption. Later deletes run it unverified, as for a
mounted binding.

The [live restore test](../../SheepShaver/e2e/run_extfs_restore.py) exercises
the loader through a real save and restore. At `0cace0d0` on Mac OS 9.2.2,
ROM v02.28, VM on, 256 MiB, coherent memory and a private clone of the W3
`quake3-installed.dsk` fixture, guest `PBHDelete` returned `-47` while the data
fork was open. The host file retained its contents. After close, the same
delete returned `0`, removed the file and left the control file intact. This
run did not compare the two memory views or exercise Photoshop Save.

The lookup stub owns initialized output slots on the guest stack instead of the
shared `fsReturn` scratch area. It restores the stack and returns a completion
marker only after the trap returns. The caller checks that marker and the mount
lifetime before reading any returned guest record. A matching FCB must have the
requested CNID and VCB. Either fork blocks deletion; no OS 9 FCB iterator layout
is guessed. Guest record access must prove backing even with the historical
XLATE compatibility opt-out.

The caller copies the resolved CNID and full host path before entering the guest.
After a negative lookup it resolves the CNID again, compares its path and host
entry inode/device identity using `lstat` on POSIX, then removes the captured path
without another guest call. This preserves dangling-link deletion and detects a
replacement symlink even when it points to the original file. Windows retains its
existing `stat` compatibility API.
It never dereferences the old FSItem after guest execution. These checks cover
same-thread guest callback rename/replacement; they do not make a host pathname
unlink atomic against an unrelated host process changing that pathname.

When the existing bounded save trace is active, `delete-fcb-lookup` records the
signed lookup result, successful refnum and copied CNID. `delete-fcb-match` records
the qualified refnum, CNID, resource-fork bit and positive match flag. These fields
contain no file names or contents. Missing trace rows are not evidence that a
file was closed.

## Focused evidence and remaining work

`python3 SheepShaver/tools/tests/test_extfs_delete_open.py` passes five tests, including
131 cases through the actual delete and lookup bodies, the real stub producer,
an independent Pascal frame decoder and a control that bypasses the busy result
and must fail. Cases include both forks, either fork left open, neither fork open,
unrelated FCBs, malformed results, foreign VCBs, unreadable records, reset/remount,
path changes and host replacement. The actual mount body is exercised with a negative two-byte `UTAddNewVCB`
output followed by a distinct sentinel word; both closed and busy deletion then
use that published binding. A control restoring the incorrect long read must
fail. Disabled tracing performs no extra FCB flag-byte read. The existing actual
ADB/ExtFS restart-reset fixture (`SheepShaver/e2e/tests/test_extfs_same_pid_reset.py`,
compiled offline, no boot) also passes. The configured production `extfs.o` compiles.

The synthetic trap deliberately supplies the documented old-SDK result; it is
not a real-ROM oracle. Independent source review and later owned v02.28 trials
supplied the separate runtime evidence: open-file refusal during GUI Save,
Save/close/reopen, exact host bytes and normal Power, then Restart/readback.
The controlled VM-on oracle passed seven Delete cases each on HFS Work and
Unix: DF only, both forks, RF remaining, both closed, unrelated DF, RF opened
first, and that RF closed. Unix's actual trace paired positive current DF/RF
refs with -47 refusals, then -43 lookup with successful removal and Delete 0.
All result writebacks were observed. Its window had zero overflow, unknown
overflow, unmatched or pending records. Stopped Work/Unix bytes and normal Power
also passed. See the [bounded results](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md#controlled-fork-deletion-on-work-and-unix).
The guest-saved VM-off arm subsequently passed the same 14 cases with normal
Power, exact readback and zero incomplete trace counts: 28 cases across On/Off.
Full final gates remain unmeasured. The combined private
package's separate mouse changes failed dragging and are not integrated.
