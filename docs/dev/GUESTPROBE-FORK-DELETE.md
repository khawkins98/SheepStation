# GuestProbe fork/delete oracle

This diagnostic extends the existing `NS_M18_DISK_VOLUME_PROBE_DIR` actor. It
measures actual File Manager results on a disposable owned volume; it is not a
storage fix, app feature or live acceptance claim. Source base: `cf6c3a00`.
The private `8f37d33e` package built and passed seven real 9.2.2/v02.28 Delete
cases on each of HFS Work and Unix in the guest-controlled VM-on arm, with
normal shutdown and stopped readback. The guard/probe production bodies are
byte-identical to the integrated storage candidate. The later guest-saved VM-off
arm passed the same 14 cases, for 28 total across On/Off. The final combined-source
observer gate remains **UNMEASURED**. See the
[controlled results](https://github.com/khawkins98/SheepStation/blob/7111f30ee30c0b15778e0e4ead8a5f4145f72a63/docs/dev/APP-LOCKED-SESSION-FOLLOWUP-2026-12-08.md#controlled-fork-deletion-on-work-and-unix).

## Wire and target

The existing host channel publishes `<seq> <verb> [args]` by atomic rename to
`cmd`. Replies remain `<seq> <verb> <body>` in `ack` and the exact in-band
`[DISK-PROBE]` line. The coordinator must bind its private profile/prefs/media,
channel, current PID/birth/lease, and operation sequence before and after each
command. No command silently retries a timeout; an uncertain result is not zero.

| Verb | Arguments | Actual trap | Reply fields |
| --- | --- | --- | --- |
| create | drive name | PBHCreate `A208` | create_err, vrefnum, generation, volume |
| delete | drive name | PBHDelete `A209` | delete_err, vrefnum, generation, volume |
| holdfork | drive name df\|rf | PBHOpen `A200` / PBHOpenRF `A20A` | open_err, fileref, fork, vrefnum, generation, volume |
| releasefork | df\|rf | PBClose `A001` | close_err, fileref, fork, vrefnum, generation, volume |

Errors are signed actual parameter-block results. Successful file refs must be
positive SInt16 values, per Apple's [TN1184, Concrete Advice](https://developer.apple.com/library/archive/technotes/tn/tn1184.html).
Negative volume/device refs are different and remain valid. Invalid signed file
refs are reported only on refusal, never retained or sent to Write/Close. Failed
Open has `fileref=NA`, not an invented reference. Failed Close reports the actual
attempted ref/status and blocks further mutating probes until Reset; it does not
retry a possibly reused number. A nonpositive or duplicate successful Open ref is CANNOT-MEASURE and blocks mutation
until Reset rather than risking a double Close.

The drive must be 1..32767. Its vRef is resolved by real PBHGetVInfo enumeration
and matching the actual drive number, never by boot-volume fallback or volume
name alone. New verbs use root dirID2 and a 1..31-byte, non-whitespace printable
ASCII Pascal name. Accept one root leaf, such as `q`, or `Unix:q` with an exact
prefix matching the resolved volume. Reject foreign prefixes, nested paths,
`.`/`..`, slash/backslash and extra arguments. A volume name containing spaces,
such as Overnight Work, is addressed by its drive plus leaf `q`; the tokenized
wire has no quoting. The bounded Pascal token is not silently truncated.

Each synchronous diagnostic trap starts with ioResult32767 as a positive pending
sentinel, before entering the guest. If it is unchanged, the operation reports
CANNOT-MEASURE, never a zero seeded by PB clearing. Ambiguous mutating results
block mutation until Reset; an unreturned Close retains ownership and cannot be
retried. Metadata lookup without a completed receipt is unavailable. Product
resolver calls do not opt into this diagnostic sentinel. No signed D0 value is
substituted for the required parameter-block receipt.

The complete cmd file must fit within 511 stored bytes, contain exactly one
terminal newline, and contain no embedded NUL or additional line. Truncated
prefixes, unterminated lines and extra newlines refuse before guest execution.
This bounds stored command bytes, not host file-read duration. Normal legacy
single-line commands keep their reply shapes.

No new command accepts an FCB/refnum/address from the host. A close selects one
of the two refs that this actor actually opened. Two simultaneous fork holds
must have identical drive, resolved vRef and provided name token; callers must
not alternate equivalent absolute/leaf spellings mid-hold. A single unrelated
hold is allowed while deleting a separately created target.

## Ownership and reset

DF and RF have two total retained slots. Legacy `hold`/`release` share the DF
slot, preserving their normal create+DF-open/close replies. `holdfork` opens an
existing target only; it does not Create, truncate or populate a resource fork.
The existing `write` can seed bytes before holding. It refuses to open a transient
third ref when both slots are occupied. A successful transient Open must also
return a distinct ref from either retained hold; duplicate results refuse before
Write/Close and block mutation until Reset. An uncertain Write close blocks new
mutating operations until Reset rather than concealing a leaked/ambiguous ref.

A nonzero boot generation owns each command and ref. The resolver's optional
expected-generation parameter is used by diagnostics; ordinary product callers
keep their existing default behavior. Immediately after each probe guest trap,
check the generation before any PB/name read or next trap. This also covers
legacy list/stat/write/hold/release; an interrupted Write never closes its old
local ref. A zero generation cannot disable the probe's check.

Reset clears retained refs and uncertainty without PBClose. A mismatched stored
epoch also discards/refuses rather than closing. The sequence counter is retained,
so the old cmd cannot replay. A tick reentry guard stays held across nested Reset
until the outer command returns. After an interrupted operation, ACK is honest
CANNOT-MEASURE; no missing Close becomes synthetic close_err0.

PB/name scratch is per-command SheepVar storage, never cached in the held slots.
Each new command reserves and initializes its own scratch. SheepVar is host-side
SheepMem stack storage (thunks.h), not a retained old-heap guest PB. The reset
path clears only refs/uncertainty; it does not release the active tick guard or
reset the ACK sequence. No old PB is inspected on the interrupted continuation.

## Real-volume sequence

Use a new private HFS Work image and a separate private Unix share with the same
fresh root leaf. For each medium, require Create0 before using that target;
existing names, unexpected results and timeouts refuse the measurement. The
following are contract expectations to measure, not offline fixture findings:

1. Create closed target → Delete0.
2. Recreate → DF hold → Delete-47.
3. RF hold too → Delete-47.
4. Release DF → Delete-47 while RF remains open.
5. Release RF → Delete0.
6. Recreate → RF-only hold → Delete-47 → Release RF → Delete0.
7. Hold an unrelated file; create target → Delete0; release unrelated hold.

Apple's [PBHDelete contract](https://developer.apple.com/library/archive/documentation/mac/pdf/Files/File_Manager.pdf#page=185)
requires fBsyErr(-47) for an open file (printed p2-189). The guard's numeric
lookup trace must separately witness the actual installed ROM's closed-file
UTLocateFCB result and match the current Unix VCB/CNID. Delete0 alone does not
prove the reason or that the caller saw NoMatch. No lookup verb fabricates it.
Do not confuse unrelated errors such as -38/-51 with a closed-file witness.

These controls do not establish GUI save/reopen, readback, file contents,
durability, Finder health, or arbitrary File Manager compatibility. Resource
fork opening here is a plain File Manager operation, not a third-party app.

## Offline controls

`python3 -m unittest -v test_disk_probe_forks` from SheepShaver/tools compiles
actual producer, resolver, tick, publish and reset bodies against a clearly
synthetic trap model. It checks selector/PB/vRef/fork binding, exact ACKs, two
retained slots, signed status propagation, unchanged legacy normal replies,
no gate-off traps, invalid arguments, uncertain-close refusal, nested idle,
sequence replay, and immediate reset refusal at each trap before PB access.
Six unsafe mutations (epoch guards, pending receipt, duplicate transient ref and
nonpositive retained ref) must fail runtime assertions. The model's
File Manager statuses validate the producer, not the real ROM or delete guard.
`tests/test_disk_probe.py` checks only Python wire validation/helper behavior.
No fixture launches a guest, mounts an image or supplies a guest address.
