# Runtime PC entry observer ([#1858](https://github.com/khawkins98/NewSheep/issues/1858))

Experimental, default off. A bounded live cached-interpreter target capture is
recorded below; other target lanes remain unqualified. This observer lets a
diagnostic identify loaded code before registering an entry address, avoiding
the stale heap-PC trap seen in the Pinball investigation. It is not a guest fix.

Literal `NS_RUNTIME_PC_PROBE=1` enables RPC method43 with two uint32 arguments:
target PC and nonzero caller nonce. It returns JSON status `disabled`, `invalid`,
`accepted`, or `already-registered`, plus the submitted PC/nonce and cap16.
Zero/unaligned PCs and zero nonces are invalid. The first accepted pair is
immutable for the process lifetime; duplicate requests are refused, even if
identical. No reset, arbitrary register selection, memory dereference, guest
write, breakpoint, or chaining change is provided.

The diagnostic caller must use the exact live lease, authenticate the target's
code bytes in that run, register a unique nonce, and retain the acceptance reply
and matching output. Acceptance means only host configuration was published;
it does not authenticate code, establish architectural address translation, or
prove that the target ran. Code can change after authentication, so retain a
post-event byte check where available and disclose any missing witness.

`RUNTIME-PC-LIVE` is emitted separately at the first observation in each lane
after publication. Matching target observations emit at most16 register rows
total across lanes: r2, r3, r31, r1 and LR, with PC, nonce, lane and hit ordinal.
`RUNTIME-PC-SUM` reports total matches, the cap and sink errors;
`RUNTIME-PC-LANE-SUM` partitions observation and matches by lane.
Without an accepted request, the summary uses PC/nonce0. Missing or failed
output is not a successful measurement.

Coverage is deliberately the existing original-native JIT dispatch boundary,
the already-selected cached exact loop adjacent to TraceDB, and uncached
interpreter pre-execution. The probe does not select that cached loop or force
interpretation; another existing observer must already select it. Other cached
loops, chained native instructions, alternate native paths, and pre-publication
events remain blind. Lane liveness does not prove target completeness, and
a zero count cannot establish that the routine never executed. No performance
or application-success claim follows from an instrumented run.

The portable `test_runtime_pc_probe.py` test covers disabled/invalid publication,
concurrent publishers, untorn PC/nonce pairing, and immutable registration. It
does not certify the RPC wire integration or live hook; those require separate
same-run receipts. The test is wired into `make test-tools-ci`.

The original native-only version's `1858-runtime-live-02` authenticated the
relocated Pinball code and validated RPC registration, but captured no target
register row. The independent interpreter store trace captured the null-base
vector writes. That failure motivated these additional existing seams; it is
not retrospectively a successful target capture. A store-PC observation gives
state before that instruction, not the incoming argument or original caller LR.

The extended `1858-runtime-live-03` authenticated the relocated first store and
captured one matching cached-exact pre-execution row, with the accepted nonce
and live r2/r31. Each of the three lanes emitted a liveness receipt; only the
cached exact lane matched the target. This establishes that bounded capture,
not complete instruction coverage, native/uncached target capture, or live
cap exhaustion. The production-observer extraction test independently checks
per-lane accounting, pre-publication/disabled silence, shared cap16 and unchanged
register values. The [Pinball evidence](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/docs/newworld-boot/I1858-PINBALL-QUIT-VECTORS.md)
retains the failed full workload and the difference between pre-store and entry
registers. No guest-fix claim follows.
