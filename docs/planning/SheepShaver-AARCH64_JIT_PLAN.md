# SheepShaver AArch64 JIT — current contract

> **Status:** 📖 Implemented baseline; optimization backlog remains · **Created:** 2026-04-17 · **Updated:** 2026-07-30
> **Why this doc exists:** Give a compact map of the PPC-to-AArch64 JIT and its remaining boundary.
> Completed bring-up phases and opcode inventories remain in Git and `CHANGELOG.md`.
> **Retire when:** architecture and runtime-contract docs cover all content below.

## Goal

Execute SheepShaver's PowerPC guest code natively on Apple Silicon while preserving interpreter
semantics, deterministic fallback, code-cache invalidation, and debuggable architectural state.

## Architecture

The interpreter is always available. With `USE_AARCH64_JIT`, translated blocks share the canonical
PPC register/state structure, use the central guest-memory helpers, and return to the dispatcher at
unsupported or state-sensitive boundaries. The JIT cache is generation/invalidation aware and uses
macOS MAP_JIT write protection.

Generated-code register conventions and helper barriers are defined by
`SheepShaver/docs/AARCH64_JIT_RUNTIME_CONTRACT.md` and the comments/static assertions in
`ppc-jit.cpp`. Those sources override historical planning prose.

## Implemented baseline

- Integer, logical, shift/rotate, compare, branch, load/store, FP, and common AltiVec lowering.
- Block cache/chaining, block-local integer and FP register allocation, native atomics, and explicit
  interpreter fallback.
- Differential instruction harness plus ROM/application-level validation.

Coverage counts belong to the harness, not this document: use `make harness-count` and
`NS_HARNESS_BATCH=1 make test-jit`.

## Remaining work

- Rare/complex opcode coverage only when a real workload or differential vector requires it.
- Lazy CR0 re-enable only after its flush/scratch hazards are closed.
- Further register allocation, chaining, trace fusion, and profiling work in
  `docs/planning/OPTIMIZATION-PLAN.md`. The fixed two-target indirect cache investigated by issue
  [#451](https://github.com/khawkins98/NewSheep/issues/451) was rejected by PR [#470](https://github.com/khawkins98/NewSheep/issues/470); any successor starts with target-distribution and miss-cost data.
- Continue tightening fallback and invalidation contracts without hiding state from diagnostics.

## Acceptance

Every handler must load all sources before destination allocation, preserve helper-call ABI state,
flush lazy architectural state before reads/exits, and have a non-vacuous differential vector.
Boot success never substitutes for opcode parity, and synthetic time or forged guest state never
qualifies a JIT result.
