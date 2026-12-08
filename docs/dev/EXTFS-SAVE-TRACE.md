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
process, not console-parent impersonation or a guest-input RPC. The existing
same-user RPC endpoint is used; external lease/peer binding remains mandatory.
No filesystem polling, debugger attachment or guest trap arms the observer.

The complete argument frame is validated before state publication. Replies are a
JSON string followed by the ordinary RPC ACK. Wrong types and extra arguments
return FAILURE and leave the persistent stream synchronized. Malformed commands
return `invalid`; disabled controls return `disabled`; a later arm returns
`already-used`. A wrong nonce cannot stop or inspect an armed window.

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
| output-wd | returned vRefNum | returned WD volume ref | returned dirID | unused |

Name classes are **0 unreadable**, **1 expected leaf**, **2 other**. Resolved path
classes are **1 expected leaf under configured root**, **2 other under root**,
**3 outside configured root**. Classification is lexical, not a physical containment or symlink-safety proof.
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

Every observer PB/name read has its own selector-specific span admission.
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
nonce rejection, selector spans, nested pairing, reset/refused writeback, host
create failure errno, path classes, unknown-selector no-read bounds, two unsafe
guard mutations, and real socketpair reply/ACK synchronization
after malformed and extra argument frames. It uses no ROM, image, mount or GUI.
These fixtures do not establish a live save result; a full emulator compile and
the registered observer gate remain required before integration.
