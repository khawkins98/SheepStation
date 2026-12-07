# Documentation concision review methodology

Use this method to make active documentation faster to scan without changing its
meaning or behavior. It applies to prose cleanup, not reorganizing documentation.

## Scope and batch shape

- Start with 5–8 related active Markdown files; expand only after review confirms
  that the changes preserve orientation and precision.
- Keep archives out of early batches. Review them later as their own bounded work.
- Do not move content, change commands, alter code behavior, or invent claims.
- Work from one documented purpose: help humans and agents find the next decision,
  action, or source of truth sooner.

## Before editing

1. Fetch the remote and verify the worktree is based on the intended `main` tip.
2. Read `AGENTS.md`, `docs/dev/HANDOFF.md`, `docs/dev/AGENT-CONTEXT.md`, `CONTRIBUTING.md`,
   and `docs/dev/HOW-WE-WORK.md`; open `docs/README.md` when ownership is unclear.
3. List the selected files and state their shared reader task in the PR or tracker.
4. Identify each file's contracts: commands, thresholds, ranges, status labels,
   links, evidence tables, and historical references. These are preservation targets.

## The reduction pass

Read each paragraph as a reader who needs to act. Keep a sentence when removing it
would change that reader's decision, command, interpretation, or confidence. Tighten
or remove it when it only repeats nearby information, narrates history without a
current consequence, or restates what a heading, table, or link already establishes.

Apply these reductions, in order:

1. State purpose and the next owning document in the opening lines.
2. Replace an explanation plus conclusion with the conclusion and the necessary
   reason.
3. Collapse repeated qualifiers and synonym lists; use one precise term consistently.
4. Turn prose lists into short bullets only when the items are parallel.
5. Link to the source of truth rather than copying its contract.
6. Remove transition phrases and retrospective narration that do not constrain the
   present action.

Prefer short, direct sentences, but do not compress a causal chain until its trigger,
effect, and limitation are still explicit.

## What must survive

- Exact commands, variable names, formats, ranges, thresholds, and gate criteria.
- Preconditions, cleanup and safety rules, exceptions, and failure interpretations.
- Evidence labels (`VERIFIED`, `SUSPECTED`, `UNMEASURED`), dates, historical tense and
  observations, commits, issue/PR references, and table rows.
- Links and the ownership boundary between documents.
- A material limitation whenever a shorter statement could overstate confidence.

If a paragraph mixes a durable rule with obsolete context, keep the rule and replace
the context with a brief dated status or a link. Do not recast a historical observation
as a current one. Flag uncertain facts for a separate factual change; do not silently
reinterpret them in a concision pass.

## Review and acceptance

- Review the diff for every deleted qualifier, negation, command fragment, and table
  row. Restore it unless the replacement retains the same constraint.
- Confirm the opening paragraph and headings expose the file's purpose and next step.
- Run `git diff --check` and `tools/gates.sh docs` at the branch tip.
- Keep one intent and one bounded batch per PR. State that it is a sample while the
  method is still being evaluated.
- In the PR, name the changed files, the reader benefit, what was not changed, and
  any remaining ambiguity.

Scale only after reviewers find the result both shorter and no harder to use. Continue
in related active-documentation batches; take archives last.
