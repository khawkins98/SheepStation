# Bounded ExtFS save observation

This diagnostic distinguishes arrival at ExtFS from a save dialog merely closing.
It changes no File Manager or storage result. It does not repair or explain a save
anomaly by itself. Live acceptance is **UNMEASURED** until a fresh built artifact
is bound to the exact owned launch lease.

## Arm one owned run

Launch an explicit owned profile/prefs with `NS_EXTFS_SAVE_TRACE=1`. All other
spellings are off. Before choosing Unix in the save dialog, the coordinator must
verify the exact current lease PID/start/run directory and the RPC peer PID, then
send method **59** with exactly one string argument:

- `arm:12345:i` arms nonce `12345`, expected leaf `i`.
- `status:12345` reports the same window and prints a summary.
- `stop:12345` stops admission and prints a summary.

The nonce is a positive uint32, supplied by the coordinator. The leaf is 1–31
printable ASCII characters, with no colon, slash or backslash. It is retained
only for classification and is never printed. This is observation of the owned
process, not console-parent impersonation or a guest-input RPC. The handler explicitly requires `rpc_peer_is_same_uid` after consuming the whole
request frame, including on Linux abstract sockets; external lease/peer-PID binding
remains mandatory. It does not require the console parent PID.
No filesystem polling, debugger attachment or guest trap arms the observer.

Exactly one required string of 1–63 wire bytes is accepted into a 64-byte buffer
including its terminator. Embedded NUL, control/high bytes and oversized bodies
are refused. This bounds accepted command storage and the capture records below;
it does **not** bound peer read duration. Draining malformed or oversized input
inherits peer-dependent poll-thread duration. Truncated or otherwise invalid
framing does not have an arbitrary recovery guarantee. The shared legacy parser
policy remains unchanged for this narrow private diagnostic.

For complete finite frames, validation precedes authorization and state
publication. Successful replies are a JSON string followed by the ordinary RPC
ACK. Wrong UID, invalid ASCII, wrong types and extra arguments return FAILURE.
The socketpair fixtures demonstrate alignment for their tested finite frames;
they do not run the production peer lifecycle. The production poll loop closes a
peer after a negative dispatch result, including RPC_MESSAGE_FAILURE. A caller
must reconnect after failure, then recheck its owned lease/peer binding before
issuing another control. Syntactically malformed ASCII commands return `invalid`;
disabled controls return `disabled`; a later arm returns `already-used`. A wrong
nonce cannot stop or inspect an armed window.

One successful arm is allowed **per process**, including across same-PID Restart.
Use three separate launches for a no-save control, a known-good Work control, and
the Unix save attempt. The observation window is 120 seconds of monotonic host
time. Expiry is checked at the next observer/control access, not by a timer or
extra guest execution. Query status or stop after the attempt: silence alone does
not establish that a window was live. Restart and ExtFS exit stop admission.

## Read the records

`[EXTFS-SAVE] armed` binds every subsequent record to the nonce. The first
admitted ExtFS arrival prints once, including selectors outside the saved classes.
At most **16 WD/volume calls**, **128 mutation calls**, and the first call for
**8 distinct unclassified selectors** are retained as paired entry/result records.
Unclassified calls have no PB decoding or helper context; their repeated calls
and distinct-selector overflow have separate `unknown_repeated` and
`unknown_overflow` counters and cannot consume either other budget. These are first-admitted budgets, not rolling history.
`overflow` counts calls omitted after a class fills. Each selected call has its
own ID and parent ID, including nested Execute68k reentry. A dropped or unselected
nested call cannot borrow its parent's record. The original signed result and
whether the EmulOp result was actually written back are printed independently.

Numeric fields use fixed labels:

| Kind | a | b | c | d |
| --- | --- | --- | --- | --- |
| dispatch | VCB pointer | FSID | unused | unused |
| name-vref | name class | signed vRefNum | unused | unused |
| new-name | destination name class | unused | unused | unused |
| input-directory | directory ID | unused | unused | unused |
| input-refnum / input-vref | signed reference | unused | unused | unused |
| determine-volume | actual UTDetermineVol result | actual status | supplied dirID | unused |
| directory | final resolver result | dirID valid | resolved dirID if valid | unused |
| path-resolved | actual successful path class | FSItem ID | unused | unused |
| host-creat / host-remove / host-rename | actual success | errno on failure | unused | unused |
| host-write | requested bytes | actual host-I/O result | errno on failure | unused |
| pseudo-fork-write | requested bytes | unused | unused | unused |
| output-refnum / output-actual | current PB output | unused | unused | unused |
| output-vref | returned signed volume/WD ref (OpenWD/plain GetVol) | unused | unused | unused |
| output-hgetvol | returned signed vRefNum | returned WD volume ref | returned dirID | unused |
| output-wdinfo | returned WD volume ref | returned dirID | unused | unused |

Name classes are **0 unreadable**, **1 expected leaf**, **2 other**. Resolved path
classes are **1 expected leaf directly at configured root**, **2 other under
root**, **3 outside configured root**, **4 expected leaf nested below root**. Classification is lexical, not a physical containment or symlink-safety proof.
It compares exact bytes without case folding and uses only the just-produced
successful `full_path` and configured `RootPath`, with no additional stat,
realpath, file open or stale scratch-path lookup. Temporary names are included as
`other`; rename/delete/move remain observable without publishing those names.
`host-rename` covers both rename and move; the selector distinguishes them.

Join a successful Open's `output-refnum` to subsequent Write/Close input refs;
failed Open outputs do not establish an association. `output-actual` is the
parameter-block output, which can be stale on an early failure; `host-write`
proves actual host I/O, and `pseudo-fork-write` explicitly distinguishes the
existing unsupported-resource-fork branch. These records contain no payload.
The ordinary Create path still returns its existing result, including its existing
close semantics; no durability claim is added.

The selector-specific output layouts follow Apple's [File Manager reference](https://developer.apple.com/library/archive/documentation/mac/pdf/Files/File_Manager.pdf):
PBGetVol pp2-150 (PDF page146) returns only its volume/WD reference in ioVRefNum.
PBHGetVol pp2-152 (PDF page148) returns ioVRefNum, ioWDVRefNum and ioWDDirID;
PBOpenWD pp2-202 (PDF page198) returns only ioVRefNum, with dirID remaining an
input; PBGetWDInfo pp2-204–205 (PDF pages200–201) has its own WD outputs. Plain
GetVol has no WD tuple. Failed/unreadable WD outputs print `output-unavailable`.
Failed Open/WD outputs remain unavailable. A failed Write's PB actual-count
output remains a raw observation, not proof that host I/O occurred.

Every observer PB/name read has its own selector-specific span admission. New
reads require a SHEEPSHAVER build and the HLE translation gate enabled, then a
real `vm_guest_buffer_host_access_ex(READ)` result of SERVED_HOST_REGION or
SERVED_TRANSLATED. The production wrapper's compatibility true/FLAT_NO_MMU
answers are never evidence of host backing for the observer. Unsupported/XLATE-
off cases print `admission-unavailable`; refused/flat/discontiguous spans remain
unmeasured, without new observer reads or production-handler behavior changes.
OpenWD's ordinary handler only forwards its PB to guest code, so its new observer
reads have an explicit extent independent of the production zero-extent entry.
Output spans are re-proved after guest execution and skipped once stopped or
expired. Restart stops post-callback sampling. `pb-unreadable` and
`output-unreadable` are non-measurements, not successful field observations.
Observer logging preserves errno and does not change ordinary error conversion.

A summary includes arrivals, class counts, overflow, unmatched ends, pending
entries, expiry, and the unclassified-selector counters. Pending entries mean an admitted call has not returned yet;
stop does not fabricate its result, and a later real return can still pair it.
Nonzero overflow/unmatched/pending bounds or invalid field observations restrict
what absence can mean. No ExtFS arrival does not locate a failure upstream; it
may justify a separate File Manager/Standard File observer only after the armed
window and positive control have been established. A titled document alone does
not establish create, write, close, destination, reopen or persistence.

## Offline verification

`python3 -m unittest -v test_extfs_save_trace` from `SheepShaver/tools` compiles
actual production observer, EmulOp boundary, host-create and RPC-handler bodies.
It checks literal-off/unarmed no-read parity, fixed budgets, expiry, one-shot and
nonce rejection, selector spans, nested pairing, reset/refused writeback, unavailable opt-out/fallback/flat
admission, actual pseudo-fork branch read parity, signed/selector-output sentinels,
host create failure errno, path classes, unknown-selector no-read bounds, two unsafe
guard mutations, and real socketpair reply/ACK alignment for tested finite
malformed/extra argument frames, embedded NUL/high/control bytes, oversized
bodies and an injected false same-UID result. The latter checks the
actual handler refusal after frame consumption; it is not an OS cross-user
endpoint acceptance test. It uses no ROM, image, mount or GUI.
These fixtures do not establish a live save result; a full emulator compile and
the registered observer gate remain required before integration.

## Review status

Independent source review of `9bccc4cf` cleared the authority, selector-ABI and
genuine-admission blockers for a **private owned control**. Accepted command
storage and capture-count bounds do not establish a bound on malformed-peer
read duration. The shared parser policy and production peer-close behavior are
unchanged. At that review, full compilation, the observer gate and live acceptance
were unmeasured. The later packaged `dbbea755` build compiled and passed package
verification; its complete observer transaction failed 14/15 on an extracted host
fixture. The separate fixture repair passed all 27 host tests. A private GUI
trial recorded creation, writing and deletion of the expected file, with unknown
selector overflow limiting absence claims. The separate probe recorded exact
bytes after normal Power, but its final context check did not qualify. See the
[follow-up report](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md#informed-gui-save-trial-j).
A later isolated guard-only package passed one ordinary SimpleText Save,
close, reopen and normal-shutdown case with exact stopped host bytes. Its
trace positively matched an open data fork and a -47 Delete refusal, while
unknown-selector overflow still limits absence claims. See
[trial K](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md#guard-only-gui-save-trial-k).
The guard and fork probe are now integrated. The combined private `8f37d33e`
package then passed all seven controlled Delete cases on both HFS Work and Unix
in the VM-on arm, including actual signed -43 lookup before a successful closed
Delete. Its trace had zero overflow, unknown overflow, unmatched or pending
records. The same package passed GUI readback after Restart and normal shutdown.
See the [controlled oracle](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md#controlled-fork-deletion-on-work-and-unix).
The later guest-saved VM-off arm passed the same 14 deletion cases with exact
readback, normal Power and zero incomplete trace counts. The complete final
branch gate remains unmeasured.
