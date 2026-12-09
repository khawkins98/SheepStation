# Bounded independent PPC differential

The opt-in fixture for [#2807](https://github.com/khawkins98/NewSheep/issues/2807)
executes the real legacy PPC-to-AArch64 compiler and `jit_interp_one` handlers,
then compares both with Unicorn 2.1.4; see the
[validation record](PPC-DIFFERENTIAL-VALIDATION.md) for audited corpus,
dependency-reduction and replay identities. It changes no shipping defaults. The method
adapts random-program differential testing described by Ptolemy `c5e4e005`
(`tests/epicycle/lab.py`); no donor implementation was copied.

## Run from a clean checkout

Run `SheepShaver/tools/sheep doctor` first, configure with
[Getting Started](../../docs/GETTING-STARTED.md#configure-and-build) (including shared ccache), and
commit source changes before collecting acceptance evidence. From repository root:

```sh
python3 -m venv /absolute/private/ppc-venv
/absolute/private/ppc-venv/bin/pip install unicorn==2.1.4
bash SheepShaver/jit-test/build-pragmatic.sh /absolute/private/new-build-receipt
make -C SheepShaver test-ppc-differential \
  PPC_DIFFERENTIAL_PYTHON=/absolute/private/ppc-venv/bin/python \
  PPC_DIFFERENTIAL_BUILD_RECEIPT=/absolute/private/new-build-receipt/invocation.json \
  PPC_DIFFERENTIAL_OUTPUT=/absolute/private/new-corpus
# test-ppc-differential then runs test-pragmatic-provenance with the same interpreter;
# alone: make -C SheepShaver test-pragmatic-provenance PPC_DIFFERENTIAL_PYTHON=...
```

The build wrapper takes the ordinary host gate lock; the driver never builds or
boots. Output must be a new owned directory outside the checkout. Use
`PPC_DIFFERENTIAL_SEEDS=16` for a smoke subset; the full frozen corpus is seeds
0..999, xorshift32-v1, SHA256
`e76b3110da2a0deb10129cf42f5a9363c36ea4f6b9e617deb94b4c66ef8c5b5b`.
Direct driver options include `--jobs 2` (bounded functional concurrency),
`--case /path/input.json` and `--minimize` for the bounded domain below.

Each run retains a UUID, build receipt, source inventory, driver, full input,
per-reference actual-loaded oracle identity, trajectory, per-lane raw logs,
architectural states and controls. The owned read-only executable copy is hashed
before and after every child; replacing the original build path cannot change it.
The build receipt must be complete PASS, include a successful build and matching
binary observation, and match current tracked source endpoints. These are file
and endpoint observations, not a hermetic compiler-input or in-memory image seal;
ignored configuration/toolchain inputs and change-and-restore between observations
are excluded. The original build file must still match at run completion.

Only macOS arm64 and the qualified Unicorn image are admitted: package `2.1.4`,
core `(2, 1, 33621247)`, SHA256
`7207c8e3d7a63118fb0bca73e01816797fd51b1d8a39a4cbc7abfd562ee59c85`.
`dladdr` resolves the actual CDLL's `uc_version` image; its selected pathname must
agree. `LIBUNICORN_PATH` is recorded and checked in every reference process.
Unknown loaders, versions, paths and hashes refuse before scoring. This hash is
platform-specific; another wheel/platform needs separate qualification.

## Execution and comparison contract

The corpus has 24..63 integer/CR/XER/forward-branch/RAM words plus appended `blr`,
PPC32 big-endian, reference model `750_v3.1`, MSR=0. Initial state is 32 GPRs,
CR, defined XER bits `e000007f`, terminal LR and CTR; all final 32-bit state,
256 RAM bytes, PC and actual executed instruction count compare exactly.
No mismatch is normalized. GPR1 is immutable and RAM accesses are aligned,
r1-relative and confined to `10001000..100010ff`; code starts at `10004fc0`.
The terminal PC is `10008000`, with hard budget 256 and child watchdog 30 seconds.
Generated encodings are the admitted validity domain; the adapter's bounds check
is not a complete reserved-field ISA validator for arbitrary replay input.

Chaining is disabled and the entire static block budget is reserved before
native entry. `NS_ICOUNT_EXACT` measures actual executed prefixes, including
conditional early exits. Dispatch entry/exit/counts partition the independent
trajectory. Every case needs a bridge-free native multi-op return and positive
interpreter handler accounting. `bridges = outer_fallback + inline_bridges +
interpreter_steps`; native semantics are `steps - bridges`. Bridges never count
as native instruction coverage. Overflow `subfeo` and `addeo` remain excluded
from native qualification even when other operations in their block are native.

Unicorn is QEMU-derived, not hardware corroboration. Its XER register API omits
split SO/OV/CA; architectural `mtxer`/`mfxer` transport outside the scored program
is checked by fixed overflow/sticky-SO/asymmetric-bit regressions. Contract:
[MPC750UM/D, sections 2.1 and 2.3.4.1.1](https://www.nxp.com/docs/en/reference-manual/MPC750UM.pdf),
[Unicorn 2.1.4 XER transport](https://github.com/unicorn-engine/unicorn/blob/2.1.4/qemu/target/ppc/unicorn.c).

## Dependency-preserving reduction and real native control

Reduction qualifies only native-only final GPR divergence in a wholly straight-line
pure-GPR program (`addi/addis`, `ori/xori`, `rlwinm`, `add/subf/neg/and/or/xor`,
without Rc/OE). Flags, carry, memory and control dependencies are refused as
UNMEASURED. Immutable initial state and stable original instruction IDs preserve
the complete GPR reaching-definition closure, exact divergent register and expected
value. Every required producer/consumer must remain, ordered, in **one actually
executed bridge-free native block**. Exact-count + no-chain and a wholly straight-line
program permit a contiguous dynamic-prefix certificate, including a terminal `blr`.
Page splits that separate required nodes refuse. Reduction is bounded to 128
attempts and 120 seconds between evaluations (each evaluation retains the child
watchdog); a capped best result is retained with `complete=false`. Missing/duplicate IDs, altered
edges/words, bridge substitutions and changed trajectories cannot qualify.

This certificate does not observe intermediate native values, prove identical
register allocation after deletion, or attribute an unknown bug to an optimization.
The separate native positive control retains original/reduced generated AArch64
bytes and full disassembly and isolates one known dirty-cache consumption defect:

```sh
python3 SheepShaver/jit-test/pragmatic-native-control.py --patch /absolute/private/cache-defect.patch
# Apply only in your owned checkout; retain the patch and source/build/run packet
# with tools/external_control_receipt.py, using the normal host-locked build wrapper.
# Snapshot the clean executable BEFORE the mutant build; restore source afterwards.
/absolute/private/ppc-venv/bin/pip install capstone==5.0.7
/absolute/private/ppc-venv/bin/python SheepShaver/jit-test/pragmatic-native-control.py \
  --clean /absolute/private/clean-SheepShaver \
  --mutant /absolute/private/mutant-SheepShaver --output /absolute/private/new-control
```

The emitted patch reads cached/dirty state **before** source loads or destination
allocation, and substitutes SUB for ADD only when equal source GPRs are already
dirty in the cache. Eight input operations reduce to `addi r3,r3,1; add r4,r3,r3`,
original IDs 2 and 4 (`38630001 7c831a14`), with exact GPR4 divergence (`0` versus
expected `12`), while clean original/reduced and mutant interpreter executions
agree with the oracle and independent serialized replay confirms the reloaded
counterexample and recomputed dependency certificate.

Removing the producer (`without_producer`) disables the injected failure while
keeping native compilation of the consumer. In addition, forcing the
five-instruction prefix through the consumer (`NS_JIT_INTERP_RANGE=10004fc0-10004fd4`,
`outer_fallback=5`, followed by one four-instruction native block) removes the
mutant failure. Because `NS_JIT_INTERP_RANGE` is evaluated at **block entry**
rather than inside a compiled block, the earlier v1 attempt (`[ENTRY+16, ENTRY+20)`)
matched no block entry, executed one nine-instruction native block with zero
fallbacks and failed (`run exit_status=1`); the claim that an interior
consumer-only range removed the failure remains withdrawn. The v2 prefix range
interprets both producer and consumer before native compilation of the suffix, so
it is a prefix-fallback control rather than consumer-only isolation. No native
defect hook ships in the emitter; see the
[validation record](PPC-DIFFERENTIAL-VALIDATION.md) for retained v1/v2 identities.

## Tiers, evidence and exclusions

`make -C SheepShaver test-pragmatic-controls` is portable stdlib-only and runs in
`test-tools-ci`; it checks frozen inputs, comparator elements, binary/build binding,
accounting, trajectory and reducer refusal controls. Actual-loaded oracle controls
and native corpora remain opt-in because of the pinned macOS arm64 dependency.
Measured integration runtime and retained receipts live in
[PPC-DIFFERENTIAL-VALIDATION.md](PPC-DIFFERENTIAL-VALIDATION.md).

No canonical IJIT/runtime dispatch, native chaining, invalidation/lifecycle,
MMU, exceptions, reservations, backward loops, arbitrary RAM, FP/VMX, OS, ROM,
boot, device or performance acceptance follows. Native overflow `subfeo/addeo`
are not qualified. Historical prototype 1,000-case evidence predates actual-loaded
oracle binding; it remains historical, never hardened-driver acceptance.
