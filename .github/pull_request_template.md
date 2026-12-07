<!-- Refs #<issue>. The full, enforced PR-body contract lives in CONTRIBUTING.md#required-pr-protocol.
     Lead with the final outcome; keep the investigation trail collapsed at the bottom. -->

> Start with the outcome in plain language for a junior engineer: the problem,
> what changes after this PR, and why it matters. The structural contract is
> checked in CI; examples and the full rationale are in
> [`CONTRIBUTING.md#required-pr-protocol`](../CONTRIBUTING.md#required-pr-protocol).

## User impact

<!-- Explain the concrete problem, resulting behavior, and why it matters. -->

## Technical summary

<!-- What the final implementation does and why. No session chronology here. -->

## Changes

-

## Acceptance criteria

<!-- Copy the bounded issue criteria and tag the measured claim VERIFIED or SUSPECTED. -->
<!-- Performance: name work eliminated/reuse/capacity, window and denominator, added
     maintenance, functional outcomes and rollback. Distinguish dynamic counts from
     static sites, metadata reuse from compilation avoided, and mechanism from timing
     qualification. See docs/dev/HOW-WE-WORK.md#accepting-performance-work. Credit sources. -->

- [ ]

## Branch-tip gates

<!-- Report actual current results: PASS, FAIL, UNMEASURED, N/A, or score=... . -->

- [ ] Fresh build from this branch where executable behavior changed.
- [ ] Applicable offline/unit gates.
- [ ] `make test-jit` reports `score=100` when JIT or shared execution code is affected.
- [ ] Applicable live or packaged journey when boot, shutdown, display, input, or storage is affected.
- [ ] Documentation/link/budget checks and `git diff --check`.

## Required PR protocol

Canonical checklist: [`CONTRIBUTING.md#required-pr-protocol`](../CONTRIBUTING.md#required-pr-protocol).

- [ ] Scope is bounded; newly exposed work has a separate issue.
- [ ] Truth/oracle/no-forge requirements are satisfied or explicitly N/A.
- [ ] Non-obvious bounds and contracts have nearby why-comments.
- [ ] Donor and licensing policy is satisfied or N/A.
- [ ] Durable docs, diagnostics, frontier, and changelog are synchronized where affected.
- [ ] Acceptance criteria and PR text were rechecked against the branch tip.

## Status / definition of done

<!-- Ready/draft, what remains, and any separately tracked successor or limitation. -->

<details><summary>Investigation trail (settled evidence and refuted paths)</summary>

<!-- Preserve useful history here so it does not obscure the actionable result above. -->

</details>
