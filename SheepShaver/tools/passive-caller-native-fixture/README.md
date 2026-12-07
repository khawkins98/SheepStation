# Passive native caller fixture

This host-only fixture compiles the **actual production AArch64 JIT** and executes
its emitted native code. It uses initialized `powerpc_registers`, existing inactive
ROM-harness machine stubs, and the byte-exact production `ppc-cpu.cpp` begin/complete
bridge and CPU execution-scope class extracted into the isolated build. Scope
entry/exit and matching predicates are the actual source; owner inputs and memory remain explicitly
**FIXTURE** state. The full CPU execute loop, guest, native CPU owner, event-time fetched
bytes/backing, VM, File Mapping and lifecycle remain **UNMEASURED**.

```sh
python3 SheepShaver/tools/passive-caller-native-fixture/run.py \
  --output /absolute/external/new-directory
```

`--baseline-source /absolute/external/preimplementation-ppc-jit.cpp` additionally
compiles a supplied original source and compares actual gate-off emitted bytes.
Ten representative native branch vectors require raw byte equality. Two existing
interpreter fallback vectors additionally contain the process address of their C
helper: only MOVZ/MOVK sequences decoding to that named helper are relocated for
comparison, with exact offsets and raw hashes retained. These are explicitly
relocation-qualified comparisons, not raw equality or general equivalence.
The baseline source hash is recorded; the runner does not assert its provenance.
The October 16 review used the unchanged JIT from base `13ed35d6b8b0d37b92c6ffb1628e0f167cde673e`.

The runner refuses existing or checkout-local outputs, waits for the ordinary
measurement lease, preregisters controls, records compiler version/hash and
compiler-derived transitive non-system dependencies, snapshots those inputs,
and compiles only the snapshot. It binds execution to a fresh nonce and binary
hash, retains exact argv/exits/stdout/stderr, and refuses source/toolchain/binary
drift. Commands have timeouts; no raw parent environment is serialized. All
outputs, including source snapshots and temporary compiler files, are external.
This focused check does not replace the coordinator's normal-lock frozen-source
composite gates or plain JIT gate.

Whole-block controls cover B/BL; conditional CR, CTR and combined predicates;
taken and untaken linking branches; taken target PC+4; exact BLR and general
BCLR with old LR; continuing fallthrough with unpublished architectural PC;
compile-time and backpatched direct chains; and the arena bclr at the deleted BTB fast
path's site, which now takes the ordinary exit exactly once ([#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4 stage 3b).
One native invocation must reach the chained block, proving actual chaining
without a fixture dispatcher loop. BCCTR deliberately retains the existing
interpreter fallback: a stub count proves backend delegation only, with actual
interpreter semantics explicitly UNMEASURED here.

Callbacks deliberately clobber NZCV and every caller-saved SIMD register. Dirty
FP allocator producers before the branch, subsequent cached use, and repeated
flushes catch the V16-V23 lifetime problem; all FPRs/vector bytes use asymmetric
patterns. The emitted wrapper preserves Q16-Q23, scratch GPRs and NZCV. The FP
allocator keeps mappings/dirty flags after flushing, so a memory flush alone
cannot protect those live native values. Gate-off emits no observer calls; the
fixture compares full architectural state against observer-on execution.

Separately labeled **SYNTHETIC compiler-state** controls inject the existing
forward table into the actual production emitter. The public legacy compiler
resets the instruction table at each block and advances PCs monotonically, so a
future forward target cannot appear in its previously compiled table. These
injected controls prove emitted-arm behavior only; they do not establish normal
reachability. (A link-stack return predictor was injected the same way until it
was deleted for [#2927](https://github.com/khawkins98/NewSheep/issues/2927): BL terminates the block, so its prediction never reached
a BCLR compile.) The exact-BLR shortcut is tested separately and is not
redirected into general BCLR for observation. Synthetic range-miss controls for
the forward emitter exercise tentative callback rewind before fallback,
preventing duplicate completion or out-of-range branches. The raw BTB chain had
the same control until [#2927](https://github.com/khawkins98/NewSheep/issues/2927) C4 stage 3b deleted that arm; its cell now checks
that the general bclr exit at the same arena site completes exactly once.

The production observer is default off and never changes fallback/chaining,
permissions or serving decisions. Native receipts carry **compiled-word** opcode
provenance, actual selected arm, old LR, selected target and PC-publication status.
Continuing paths do not publish PC solely for observation. A begun instruction
that bails to Mixed Mode does not produce a native completion; its existing
interpreter handler owns execution. Exception/RFI and legacy dyngen
`FOLLOW_CONST_JUMPS` remain uncovered, and code/backing is not reauthenticated.
The bounded core therefore refuses complete native caller readiness.

From `SheepShaver/`, automatic entry:

```sh
python3 -m unittest tools.passive-caller-native-fixture.test_native_fixture -v
```

Set `TMPDIR` to an external artifact root if a particular evidence owner is
required. Tests retain their external run directory and print its path. On unsupported
platforms the native execution unit is explicitly skipped as UNMEASURED; the
focused runner refuses execution outside Darwin arm64.
