# JIT Style Decision

> **Status:** ✅ Standing guidance · **Created:** 2026-04-24 · **Updated:** 2026-07-29
> **Why this doc exists:** Preserve the small set of design rules that should survive individual
> JIT implementations. Historical comparison and advocacy are recoverable from Git.
> **Retire when:** these rules are fully represented in the runtime contract and CONTRIBUTING.

## Decision

Prefer explicit architectural state, bounded block-local optimization, and observable helper/
fallback boundaries over hidden cross-block state. Add sophistication only after the simpler design
is correct, measured, and insufficient.

## Why

The expensive failures in both JITs came from invisible ownership: stale flags, registers assumed
live across helpers, source/destination aliasing, cache targets surviving invalidation, and host
state being mistaken for guest state. A locally redundant load or writeback is cheaper than silent
corruption that appears many blocks later.

## Rules

1. Architectural state has one owner and is materialized at every externally visible boundary.
2. Load all guest sources before assigning/storing a destination.
3. Flush lazy flags/registers before interpreter fallback, helper calls that observe them, block
   exits, exceptions, and code-cache transitions.
4. Treat helper calls as ABI barriers unless a documented contract proves otherwise.
5. Register allocation begins block-local. Cross-block pinning requires an explicit chain-entry,
   invalidation, exception, and fallback ABI.
6. A gate is an experiment or rollout mechanism, not the final design. Give it a default, evidence,
   and retirement condition.
7. Keep the interpreter as the semantic oracle, while accounting for replay artifacts such as
   guest-memory RMW and timer starvation.
8. Verify emitted machine instructions and use non-vacuous differential operands.

## BasiliskII

Favor immediate 68k architectural writeback and simple direct lowering. Introduce cached/lazy state
only for a measured bottleneck with complete exception/helper synchronization.

## SheepShaver

Block-local PPC register allocation and chaining are established, but block boundaries remain the
default coherence point. Preserve Mixed Mode, MMU, icbi/isync, and interpreter-fallback semantics;
do not turn a frequent branch into a native fast path without proving its full transition contract.

## Performance posture

Measure execution-weighted cost before adding persistent state. Prefer changes that remain easy to
disable, inspect, and compare against the interpreter. The open performance work is tracked in
`OPTIMIZATION-PLAN.md`; the binding generated-code ABI is
`SheepShaver/docs/AARCH64_JIT_RUNTIME_CONTRACT.md`.
