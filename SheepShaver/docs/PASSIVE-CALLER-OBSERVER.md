# Passive caller and writer observer

This default-off diagnostic records the actual architectural-helper SDR1 writer
and executed branch edges in one fixed research window. It makes no serving
choice, forces no interpreter fallback, and confers no ownership lease. Host
fixtures establish recorder/checker behavior only. Native guest caller,
translation correctness, VM/File Mapping activity, timing, and lifecycle remain
**UNMEASURED**.

Arm-specific window: the reviewed Universal 9.2.2 / media-native v02.28 / hybrid VM
policy (the pre-[#3451](https://github.com/khawkins98/NewSheep/issues/3451) default; reproduce it with `NS_M18_GUEST_VM_OFF=1`; saved guest VM
preference UNQUERIED) / private installed-games ATA /
Rage128Ps / R100 off / JIT candidate has writer PC `00f10604`, entry `00f10000`,
and internal initialization entry `00f104a8`. These selectors are static candidate
addresses, not authenticated runtime identities. The recorder admits only that
writer PC. Branches qualify when their actual source **or actual selected target**
is in `[00f10000,00f11000)`, including incoming edges from outside. Filtering
precedes recorder identity binding. This is a bounded address window, not a
complete routine extent or a portable ROM-family feature.

Set `NS_PASSIVE_CALLER_OBSERVER=1` and independently supply
`NS_PASSIVE_CALLER_NONCE` (16..64 ASCII letters, digits, `_`, `-`) before process
startup. Configuration latches once; absent/malformed settings emit no packet.
Nonce is a diagnostic join token, not a replacement for the slot lease or the
source/build/media identity receipts. This document authorizes no guest run.

The separate `ns-passive-caller-v1` schema leaves the earlier
`ns-native-transition-v1` producer, collector and checker unchanged. New records
are JSON lines drained once at normal exit. Each record has nonce, sequence,
actual CPU owner cookie, diagnostic thread token, execution depth and existing
CPU scope serial. Thread token is a hash of the actual C++ thread ID, local to
this process; it is not a persistent identity. CPU and thread are pinned at the
first admitted event. A different depth/scope also poisons continuity, including
reentry that restores numerically identical registers. A normal execute-scope
transition across this narrow observation is consequently a refusal.

The SDR1 seam brackets assignment with `PRE_ASSIGN`, `POST_ASSIGN`, and
`POST_NOTIFY`. The last phase identifies the original conditional notification
boundary, including `notified=false` when the existing condition skipped it.
Snapshots include fetched helper opcode, source GPR/value, all GPRs, LR, CTR, CR,
SP, MSR, SDR1, SR0..15 and initialized BAT0..3 U/L pairs for instructions/data.
Separate high-BAT storage is **unavailable and never read**. The adapter first
checks the existing thread-local CPU execution scope against the actual register
pointer and revalidates that same scope/depth after the final register/PML copy,
so reentry during the last sample refuses instead of relying on a later event.
It never reads guest memory or dereferences a guest flat pointer.

PML snapshots are copied through the existing non-creating API. Availability,
full register parity, and diagnostic generation are separate fields; missing PML
is not zero-valued authority. Parity is sampled after notification as well as at
earlier phases. It does not establish PTE/backing exclusion, physical ownership,
complete mutation coverage, permission, or a valid cache lifetime.

Interpreter branches record after PC and LK commit, saving old LR before the
branch. Native AArch64 instrumentation has a separate executed-edge bridge;
its coverage is partial until the native path audit and compiled fixture qualify
each emitted path. Native opcode provenance is **compiled-word**, not a fresh
instruction-memory read or runtime code/backing attestation. Helper opcode
provenance is **already-fetched-helper-word**. Neither should be relabeled as the
other. An explicit selected-edge target and taken flag avoid confusing a taken
branch to PC+4 with fallthrough. The core/checker independently decode BO/BI,
post-decrement CTR, CR, displacement, old LR/CTR target and post-LK LR. Native
intra-block fallthrough may leave the architectural PC spill unpublished;
`execution_pc_valid=false` then preserves the raw sampled PC and validates the
actual selected edge without writing PC for observation. Helpers require a
published PC. Mixed Mode fallback must be attributed to its actual helper lane.

RFI/exception entry, legacy dyngen constant folding, unobserved direct register
writes, SR/BAT mutation events, all memory-serving endpoints, and code/backing
identity remain unavailable. The observer never asserts `caller_ready=true`.
A caller chain requires same-scope incoming witnesses for both the outer entry
and the internal call; LR alone is insufficient because internal linking can
replace it. Missing incoming classes or source-code backing prevent sufficiency
regardless of a structurally valid packet.

Memory is fixed: 224 rolling incoming branch slots plus 32 reserved writer-phase
slots. Wrap/drop increments an explicit loss counter and permanently refuses
continuity, while retaining recent edges and writer snapshots for inspection.
Writer slots cannot be consumed by early branch traffic. There is no capture-time
allocation, formatting, flushing or file I/O. A mutex serializes producers with
one shutdown drain; immortal runtime storage prevents a late exit callback from
using a destroyed mutex. Shutdown admits no later records. Reader, recorder and
sink calls preserve errno. Enabled observation adds synchronization/runtime
helper cost; perturbation has not been measured. A crash before drain leaves an
incomplete packet and cannot pass the checker.

Host verification:

```sh
NS_PASSIVE_CALLER_ARTIFACT_ROOT=/absolute/owned/artifact/directory \
  PYTHONDONTWRITEBYTECODE=1 python3 -m unittest discover \
  -s SheepShaver/tools -p test_passive_caller_observer.py -v
python3 SheepShaver/tools/passive-caller-observer/check_packet.py packet.jsonl \
  --nonce intended_run_token --writer-pc 0x00f10604
```

The first command compiles the same production core/phase/branch seams and
byte-extracted actual Reader/native export/SDR1 notification adapter into an
external host fixture. Controls cover disabled/malformed settings, errno,
wrong opcode/PC/source, missing notification/PML, LR clobber, conditional LK,
taken PC+4, direct/indirect taken/not-taken, CPU/thread/depth/scope changes,
reentry serial change, bounded loss and concurrent shutdown. Synthetic fixtures
are labeled host-only. Adapter CPU-scope and PML dependencies are modeled; this
proves callback wiring without qualifying the modeled owner as runtime authority.
Four separately compiled wiring mutations exercise late PRE, early POST, omitted
notification and omitted boundary. The late-PRE control is caught by the fixture
initial-state witness; a generic packet checker cannot distinguish every same-value
write from a late sample. Compiler absence is an error, never a skipped success.
The checker returns `HOST_STRUCTURE_ONLY` for a complete synthetic writer with
notification and PML parity; it returns exit 2 on structural refusal.
`--require-caller` always refuses current sufficiency. The retained real v1
packet is a negative control and cannot supply these missing facts.

New observer paths require the observer gate route in
[CONTRIBUTING](../../CONTRIBUTING.md#build-and-gate-selection), including native
code gates for codegen changes. Host fixture success is not a native rebuild,
JIT equivalence result, guest execution, ownership, or boot acceptance.
