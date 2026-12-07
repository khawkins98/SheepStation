# PPC differential integration validation

Status: **VERIFIED bounded corpus and dependency-reduction qualification, 2026-11-02.**
Completes [#2807](https://github.com/khawkins98/NewSheep/issues/2807).
This fixture changes no shipping defaults and establishes no OS/ROM/boot or
performance acceptance. Retirement: keep this maintained record with the fixture
and retain superseded runs with their limits.

## Evidence checkpoints

The executed corpus source candidate is `d72694b6c05a5ec3e020f9867eb9f8b53ed698ec`,
based on `bd87539c5491785e7991d748a3522b1f88370d60`. Commit
`701c4d13260639a43370eafa2bad251645d7117e` updated the specialized control script
to force the five-instruction prefix at block entry (`[ENTRY, ENTRY+20)`); commit
`d00a44464f8e92deb9d8579db17a0edf54321521` registered `pragmatic_cpu_fixture.h`
directly in `tools/observer-tier-surfaces.txt`; and commit
`7fbd5a3ef13b7b7b1b5a0ba54986c67a5ac6a287` ran `test_pragmatic_controls` under
`python3 -m unittest -v` so `tools/gates.sh` scores its module name rather than
`__main__`. The measured driver, adapter and C++ executable sources remain
unchanged from the corpus candidate (`macho-loaded-v1` build ID
`c1deaabd2b798741eaecb225a825166476ab2ae1d336579305c76e34049a7a96` matches
across both checkouts). Historical prototype 1,000-case results at `4a16f47b`
predate per-reference loaded-image binding; they are distinct from the fresh
hardened corpus below.

Durable maintainer-local evidence root (not distributed with the repository):
`<maintainer-worktree-parent>/issue-2807-evidence-20261102/`.
All artifacts, including the superseded v1 native control attempt, are retained
verbatim. Earlier source review, design advice and corpus audit reports are
`ppc-candidate-a75f35c68-review.md`, `issue-2807-ppc-design-advice.md` and
`ppc-final-evidence-audit.md`.

## VERIFIED fresh hardened corpus

Arm: macOS arm64, PPC32 big-endian `750_v3.1`, MSR=0, no ROM/OS/boot medium;
legacy compiler and handler fixture, chaining disabled, bounded integer/CR/XER,
forward branches and aligned 256-byte RAM. Seeds 0..999, xorshift32-v1:

| Observation | Retained result |
|---|---|
| Corpus | 1,000/1,000 agree, zero unexplained defined mismatches |
| Semantic steps | 37,124 = 36,648 native + 476 inline bridges |
| Dispatch | 7,474 native calls; outer fallback 0 |
| Mixed programs | 358; each case has live native multi-op and handler witnesses |
| Overflow encodings | 247 subfeo + 229 addeo, bridge coverage only |
| Runtime | 710.357854 seconds, loaded-host diagnostic cost; no speed claim |

Retained packet: `corpus-1000-hardened/{manifest.json,summary.json,source-manifest.json}`,
all `seed-NNNN.json` and raw native/interpreter logs. The source/build receipt has
clean equal tracked endpoints at the executed candidate. Identities (SHA256):

| Object | Identity |
|---|---|
| Run UUID | `e0072429-5e7a-4f26-8048-e74ff645b3d6` |
| Canonical corpus | `e76b3110da2a0deb10129cf42f5a9363c36ea4f6b9e617deb94b4c66ef8c5b5b` |
| Measured driver | `fa3162ae5c7f317e6860d6f928ed982563e5fb77a83ddf94dd24597310ce1880` |
| Owned clean executable (`issue-2807-ppc-differential` worktree) | `bd5b35cc1c230de5dab912c8186ed3bd8df274e15c7cd244f5597ddb92221f89` |
| Clean executable `macho-loaded-v1` build ID | `c1deaabd2b798741eaecb225a825166476ab2ae1d336579305c76e34049a7a96` |
| `build-v3/invocation.json` | `3a96a2c01657d8a60746965a314d28ff0de86c802652dd5086d8195698babe30` |
| `oracle/libunicorn.2.dylib` | `7207c8e3d7a63118fb0bca73e01816797fd51b1d8a39a4cbc7abfd562ee59c85` |

Unicorn package 2.1.4, core `[2,1,33621247]`; every reference binds the
`dladdr`-selected image, CDLL pathname, core and `LIBUNICORN_PATH` to the manifest.
This is on-disk file and tracked endpoint binding, not an in-memory seal or
hermetic compiler-input attestation. Ignored/untracked/configure/toolchain inputs,
concurrent replacement and change-and-restore races remain excluded.

Retained `portable-controls.log` and `portable-controls-v2.log` report 13/13 PASS;
`provenance-controls.log` and `provenance-controls-v2.log` report 11/11 PASS.
Controls cover comparator corruption, PC/lane/budget/native-witness/accounting
refusals, executable corruption and original-path replacement isolation, forced
entry fallback, and fixed overflow/sticky-SO/asymmetric XER transport. State
corruption is comparator evidence, not native defect injection. Portable controls
run in `test-tools-ci`; pinned native/oracle runs remain opt-in.

## VERIFIED specialized native packet (v2) and superseded v1 record

The completed v2 packet `native-defect-packet-v2/manifest.json` (SHA256
`f246d8eb8052dbc79029d0b0be09512cabd01081b6b071f90a9cffd33fbbf297`, validated
by `tools/external_control_receipt.py validate`) records `status=RECORDED`,
`complete=true`, `build exit_status=0`, `run exit_status=0` and
`observed_match=true` at `7fbd5a3ef13b7b7b1b5a0ba54986c67a5ac6a287`:

| Object | Identity (SHA256) |
|---|---|
| Clean executable (`main` checkout, `clean-SheepShaver-v2`) | `ea1a3d272d5daaf42a11eb3fb07af053943e05b6d62f11bc3c7ff7492d8382e1` (`macho-loaded-v1` `c1deaabd2b798741eaecb225a825166476ab2ae1d336579305c76e34049a7a96`) |
| Clean `build-v4/invocation.json` / post-restore `build-v5/invocation.json` | `d6eca6dd1568e3b63888cd13cb4a07eb60e2dd5a05459b017dcbeb976363461e` / `a7716c19f1a1de208aa26966ada597147330cbeb81bb192aa8c536ca8ee5bdd1` |
| Mutant executable (`mutant-build-v2`) | `da41b721e6a17f7a828d59ee1fe105415b4328b5c618073936a44fffb8dcff86` (`macho-loaded-v1` `ee8b3862d087bd94a12b6e0e6bac9347c841b348fdd1175bcb98716fd6f4fa07`) |
| `mutant-build-v2/invocation.json` | `23c057726b6684d60b4d9ab7c7e3291f616262e85144a5db265c7208c22d6493` |
| Patch `source.diff` / patched `ppc-jit.cpp` | `21c4fd8d79d9643a5f314466538c359f78259dc1e6315f5b3df48a89ae929d00` / `a7c3f25304a4a44bfbb19704d2c7d9bc7af58b9a7e35c5f80ac5bfdaa4d01dbe` |
| `pragmatic-native-control.py` | `a2bded28f562f1ac3fa7d8f9c112692b98ca9b1451aabd2e323370acb2189604` |
| `native-control-v2/case.json` | `dabe1c84d4731481fe919b38f06a40e33000204e1c51a732ad0f854a29d41e61` |
| `native-control-v2/counterexample.json` | `4c46b151a196692d97c30a4d8e9b514191d93123fe3c4d8d29b05dfb00ca60dc` |
| `native-control-v2/certificate.json` | `7ca675e0456b4d744dadce21b51a7f1c817dbeafcb9093a97ea14d42d44b36ed` |
| `native-control-v2/results.json` | `be3926a24281814ce8dee1620b56140356d779680b533a7745adbbb05957b727` |
| `serialized-replay-v2.json` | `5a075d41307032ca7ffdf43ac1d56ee766cbb34af46cc4f9377436d82e1ec205` |

Original/reduced clean native and interpreter agree with the oracle (`r3=6`, `r4=12`);
mutant native GPR4 is `0` versus expected `12`, while mutant interpreter is `12`.
Reduced words `38630001 7c831a14` retain IDs `[2, 4]` and execute with return in
one bridge-free three-instruction native block (`264` bytes). Disassembled native
code (`clean-reduced.asm` versus `mutant-reduced.asm` at offset `0x60`;
`clean-original.asm` versus `mutant-original.asm` at offset `0x78`) confirms clean
`add w22, w21, w21` (`0x0b1502b6`) versus mutant `sub w22, w21, w21` (`0x4b1502b6`)
after `add w21, w21, #1`. Removing the producer (`without_producer`) yields
`r3=5`, `r4=10` in both lanes. Forcing the five-instruction prefix through the
consumer (`NS_JIT_INTERP_RANGE=10004fc0-10004fd4`) executes five outer-fallback
interpreter steps (`10004fc0..10004fd4`) followed by one four-instruction native
block (`10004fd4..10008000`) and restores agreement (`r3=6`, `r4=12`). Independent
serialized replay (`replay-reduction-v2.py` -> `serialized-replay-v2.json`) reloads
`counterexample.json` and confirms clean agreement, mutant native-only GPR4
divergence and identical dependency certificate.

Superseded v1 record (`native-defect-packet/manifest.json`, mutant SHA256
`67b629f077e6498588713b2a9aab62bc11873243d1d82ddec915f19f52956b22`, `run exit_status=1`):
the v1 attempt used interior range `[ENTRY+16, ENTRY+20)`, which matched no block
entry because `NS_JIT_INTERP_RANGE` is checked only at block entry, resulting in
zero fallbacks and persistent GPR4 failure (`forced consumer fallback did not
remove mutant failure`). The earlier claim that an interior consumer-only range
removed the failure remains withdrawn; v2's `[ENTRY, ENTRY+20)` interprets both
producer and consumer before native compilation of the suffix, so it is a
prefix-fallback control rather than consumer-only isolation.

## Invalidation inventory and branch-tip gates

Separate inspection of `SheepShaver/src/machine/test_guest_instruction_jit_live.cpp`
and the native content-reuse lifecycle fixture confirmed existing coverage for
opcode/PTE drift, geometry and native-code generation/lifetime checks. No concrete
missing actual writer-path regression was identified in this wave, so no separate
invalidation fixture was added; this is an inventory scope note, not a claim of
full lifecycle/MMU invalidation coverage.

- [x] Fresh frozen corpus and bounded native/bridge conservation independently audited.
- [x] Source review and measured identities retained, distinct from historical prototype.
- [x] Specialized dependency control completes with its intended prefix-interpreter and producer-removal witnesses (`native-defect-packet-v2`).
- [x] Final `case.json`, `counterexample.json`, `certificate.json`, `results.json` and independent serialized replay (`serialized-replay-v2.json`) qualify.
- [x] Applicable branch-tip `tools/gates.sh task-observer` (including plain `make -C SheepShaver test-jit`) and documentation checks complete.

Reduction is limited to whole-program pure-GPR straight-line inputs without
Rc/OE/carry/flags/memory/branches. Its certificate preserves def-use closure and
bridge-free block membership, not intermediate values or general optimization
causality. Generated encodings are valid-domain inputs; arbitrary replay reserved
fields are not exhaustively validated. Unicorn is QEMU-derived, not independent
hardware corroboration. No canonical IJIT, chaining, invalidation/lifecycle,
MMU, exceptions, backward loops, FP/VMX, OS/ROM/boot, performance or general CPU
claim follows. See the [execution contract](PPC-DIFFERENTIAL.md).
