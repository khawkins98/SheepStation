# Refuse deletion while a shared file is open

This candidate makes ExtFS return `fBsyErr` (-47) when the guest tries to delete a
file whose data or resource fork is still open. The check runs before
`extfs_remove`, which can remove both the file and its metadata helpers.

It is an isolated source candidate. It has not been validated by a fresh app
save/reopen, host-byte comparison and normal guest shutdown. The observed save
failure is not yet claimed fixed.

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
lookup. It refuses -38, -51 and all other errors. Actual 9.2.2 open/closed behavior
still needs a controlled live witness; an offline trap fixture cannot prove it.
No SDK bytes or disassembly are included in this repository.

## Checks before host removal

The dispatched VCB must match the exact VCB recorded after successful
`UTAddNewVCB`, together with its real volume reference, drive and file-system ID.
A readable foreign VCB is insufficient: it could also return "not found".
Reset, successful matching unmount, exit and each new mount invalidate the old
binding epoch, including reuse of the same guest address.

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

`python3 SheepShaver/tools/test_extfs_delete_open.py` passes four tests, including
37 cases through the actual delete and lookup bodies, the real stub producer,
an independent Pascal frame decoder and a control that bypasses the busy result
and must fail. Cases include both forks, either fork left open, neither fork open,
unrelated FCBs, malformed results, foreign VCBs, unreadable records, reset/remount,
path changes and host replacement. The actual mount body is exercised with a negative two-byte `UTAddNewVCB`
output followed by a distinct sentinel word; both closed and busy deletion then
use that published binding. A control restoring the incorrect long read must
fail. Disabled tracing performs no extra FCB flag-byte read. The existing actual
ADB/ExtFS restart-reset fixture also passes. The configured production `extfs.o` compiles.

The synthetic trap deliberately supplies the documented old-SDK result. It does
not establish that a real 9.2.2 trap returns the same result or that Finder will
handle the refusal as expected. Before integration or a fix claim, independently
review the source and run an owned v02.28 app trial that positively records the
open-file refusal, closes both forks, permits deletion, saves and reopens the
intended file, compares host bytes, and shuts down normally. Full gates remain
unmeasured for this candidate.
