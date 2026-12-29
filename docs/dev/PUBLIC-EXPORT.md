# Public export: building the curated public tree

The 1.0 public repository is the real upstream SheepShaver history plus **one squashed import
commit** of a curated tree ([#3646](https://github.com/khawkins98/NewSheep/issues/3646)). This
private repository stays whole as the archive. Two files make the curated tree reproducible:

- [`tools/public-export.toml`](../../tools/public-export.toml) is the reviewed manifest. It lists
  the excluded paths in groups, each with a reason, and a `[[keep]]` allow-list of files that tools
  read, which wins over any exclude. It also names the checkers to run. All of `docs/` is
  `[curated]` and default-deny: a file there ships only when it is listed as reviewed-public
  or kept. A new file nobody reviewed is excluded and reported as UNREVIEWED. Code outside
  `docs/` is default-allow.
- [`tools/public_export.py`](../../tools/public_export.py) exports one source commit into a plain
  directory. It never deletes, moves or commits anything here, and never creates or pushes a
  repository.

## What the export does

1. Writes every tracked blob at the source commit except the excluded paths. It reads the blobs
   with `git cat-file`, so `.gitattributes` export rules cannot change the result. Modes and
   symlinks are kept. A `[[replace]]` entry (`path`, `from`, `reason`) ships the `from` file's
   bytes at `path` instead. Both are read from the source commit, `from` is not shipped at its
   own path, and a missing, symlinked or excluded file on either side fails the export. The
   public `CHANGELOG.md` is built this way from
   [`tools/public/CHANGELOG.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/tools/public/CHANGELOG.md) (releases only, because the
   private changelog cites private commit IDs), and the fresh short public `docs/dev/HANDOFF.md`
   is built from [`tools/public/HANDOFF.md`](https://github.com/khawkins98/NewSheep/blob/c2c6b8bad426123ff94b6f193ad6ae47a6be905f/tools/public/HANDOFF.md) (keeping the full
   campaign handoff intact in the private archive). Replacement sources land in another directory,
   so they must not use relative links. The replaced text gets the link and `#N` rewrites below.
2. Rewrites each Markdown link that points at an excluded file or directory into a link into the
   private archive, pinned to the source commit, keeping any query and anchor:
   `https://github.com/khawkins98/NewSheep/blob/<sha>/<path>#anchor` (`/tree/` for a directory).
   It covers inline links and images in `*.md` (titled, `<bracketed>`, parenthesised and
   percent-encoded destinations), reference definitions, and HTML `href`/`src`. It skips code
   spans and fences, using `check_doc_links.py`'s own fence rules. Any link that still resolves
   to an excluded path **fails the export** with its file and line. Readers can ask the
   maintainer for access; `docs/README.md` says so.
3. Rewrites bare issue and PR references such as `#1234` in Markdown into links into the
   private archive, `[#1234](https://github.com/khawkins98/NewSheep/issues/1234)`. The public
   tracker restarts at #1, so a bare `#1234` would link to an unrelated public issue. The
   visible text stays `#1234`, and a heading keeps its anchor because GitHub slugs a link by its
   text. This repository keeps the short form; only the export changes. `[issue_refs]` in the
   manifest holds the on/off switch, the target `repo`, the file `globs` (default `**/*.md`),
   `max_issue` and `min_unqualified`. Only prose is rewritten. These are skipped:
   - fenced code, code spans, and multi-line HTML comments
   - `<!-- BEGIN GENERATED -->` blocks (see below)
   - bracketed text, which covers link text (`[#12](url)`) and shortcut links (`[#12]`)
   - link destinations and anchors (`(#heading)`)
   - HTML tags and comments, and URLs
   - `#0x...` and colours (`#fff`, `#000000`); a reference is 1 to 5 digits with no leading zero
   - qualified references (`owner/repo#12`), HTML entities (`&#8212;`), and numbers glued to a
     word (`abc#12`)
   - numbers above `max_issue` (`emaculation #7159`)
   - numbers below `min_unqualified` (100), unless "issue", "PR" or "pull request" directly
     introduces them (`PR #21`, `issues #4/#5`). Most small numbers are ordinals, such as
     `audit #6`, `checks #1/#3/#4` and POKE-LEDGER row ids. At 100 and above, every candidate is
     linked.

   A skipped reference stays bare text. That is the state before the export, never a wrong link.
   Generated views need their source rewritten too. `[[issue_refs.generated]]` names
   `DIAGNOSTIC-INDEX.md` and its records file, `instruments.yaml`. The records' quoted strings
   get the same link and `#N` rewrites, so `env_inventory.py check-generated`, a required check,
   still passes in the export. ADDRESS-CODEX's generated sample is left bare: its source,
   `addresses.tsv`, is also byte-embedded in C++. The report counts every reference left bare,
   by reason.
4. Filters `tools/claim-reference-registry.json`. A reference to an excluded file (or to a
   `[[replace]]` target whose replacement dropped the `CLAIM-REF` marker, such as the short public
   `docs/dev/HANDOFF.md`) is dropped. A claim left with no reference is removed, and a withdrawn
   one moves to `exempt_withdrawn`, naming the archive commit, so the [#1572](https://github.com/khawkins98/NewSheep/issues/1572) ratchet still holds.
5. Searches the export for the manifest's `forbidden_text` (the [#2536](https://github.com/khawkins98/NewSheep/issues/2536) stub banner).
6. With `--check`, runs the manifest's checkers **inside the export** (in a throwaway `git init`
   that is deleted afterwards). `commands` must pass. They include
   `check_test_references.py` (no runner names a test the export removed) and the root tool
   tests (`tools/test_*.py`), run inside the export. `advisory` commands are run and reported
   but do not fail the export; they hold known blockers until they are fixed here.
7. Writes `<out>.report.md` and `<out>.report.json`. They give the source SHA and the remote
   branches containing it, the tool version and sha256, the manifest sha256, file and byte counts
   before and after, exclusions per group, links rewritten per target, issue references
   rewritten per file, registry changes, check
   results, and path *mentions* (prose, code comments, JSON) that point at private files and were
   **not** rewritten. Nothing is added to the exported tree, so it stays exactly the source minus
   exclusions plus rewrites.

## Running it at cutover

```sh
git fetch origin
git tag -a public-import-source origin/main -m "Source of the public import"   # Phase 3 step
python3 tools/public_export.py --rev public-import-source --out /tmp/sheepstation-import --check --strict
```

By default the manifest is read **from the source commit**, so rerunning the same commit gives
the same tree. `--manifest FILE` uses a working copy instead, for trying out manifest edits. The
source commit must be on an `origin/` branch (fetch first), because every rewritten link pins it.
The output directory must be empty or absent. `--strict` requires `--check`, and also fails on
warnings (an unreviewed file in `docs/`, a manifest pattern that matches nothing, a dangling
symlink) and on any advisory checker.

Then build the new repository with `tools/public_cutover.py` (next section), which runs this
export itself.

## Building the public repository

[`tools/public_cutover.py`](../../tools/public_cutover.py) builds the public repository in a
local directory, following the [#3646](https://github.com/khawkins98/NewSheep/issues/3646) history plan. It **never pushes and never creates a GitHub
repository**; it prints the push commands for the maintainer to run by hand.

```sh
git fetch origin
python3 tools/public_cutover.py --out /path/to/sheepstation \
    --author-name "Maintainer Name" --author-email maintainer@example.org \
    --rev public-import-source
python3 tools/public_cutover.py ... --dry-run    # validate and print the plan, fetch nothing
```

`--author-name` and `--author-email` are required and have no default. Git runs with global and
system config disabled, so the identity comes only from these flags; the rehearsal found a work
email in the global config. Every commit the tool makes (the cherry-pick's committer, the
import and the stamp) uses one date: `--date`, or by default the source commit's committer date.
The same inputs therefore always give the same commit IDs; the unit tests check this. `--manifest FILE` reads the manifest, including `[cutover]`, from a working copy
instead of the source commit.

`[cutover]` in `tools/public-export.toml` pins the lineage, with full SHAs:
`rcarmo/macemu-jit@e020f0de4` and its tree, the cebix `d26ae37e3` cherry-pick and its result
tree, and the merge-base witnesses (kanjitalk755 and cebix). The tool:

1. Initialises a new repository and fetches the lineage base by SHA from GitHub, without tags.
   It checks the base out as `main` and verifies its tree.
2. Cherry-picks cebix `d26ae37e3` (`-x`), and fails unless it applies cleanly and gives the
   pinned tree.
3. Runs `public_export.py --check --strict` for the source SHA into a temporary directory.
   A SHA that is not on an `origin/` branch is refused. The export report is saved next to
   `--out` as `<out>.export-report.md` and `.json`.
4. Replaces the working tree with the export, adds it with `git add -A -f`, and commits one
   import commit. Then it compares every committed path, mode and blob ID with the export.
   A plain `git add -A` lost 45 force-tracked files that `.gitignore` matches in the rehearsal;
   this comparison fails on any such loss. The commit message names the source SHA and the
   private repository, and says that history before 2026-06 is upstream lineage. Any
   `Co-Authored-By`, `Claude-Session` or generated-by line fails the build.
5. Never fetches from the private repository. URLs that point at `--remote` or at
   `[cutover].source_repo` are refused, and only `https://` URLs are accepted. `file://` needs
   `--allow-local-upstream`, which only the unit tests pass; a bare path is never accepted.
   Afterwards the tool garbage-collects and asserts that there are no tags, no remotes and no
   ref other than `refs/heads/main`, and that `main` is exactly base, cherry-pick, import and
   stamp. It also asserts that the private source commit object is absent.
6. Makes a **stamp commit** after the import (see below), which changes only
   `docs/dev/HANDOFF.md`, and runs `check_handoff_freshness.py` in the built repository.
7. Requires a merge-base with each witness, using temporary refs that are deleted again. It
   checks that `docs/archive/`, the stub banner and `.claude/` are absent, and runs the
   manifest's `[checks].commands` in the built repository. Then it prints a summary and the
   push commands. The summary is also written to `<out>.cutover-summary.json`.

> **Since the cutover:** this repository has retired `docs/dev/HANDOFF.md` and
> `check_handoff_freshness.py`. The stamp below still applies to private source commits that carry
> them; the tool makes no stamp commit when the file is absent.

**HANDOFF freshness.** `docs/dev/HANDOFF.md`'s `RIGHT-NOW-VERIFIED-AT` marker names a private
commit, so `check_handoff_freshness.py` (part of the docs gate) would fail on a fresh public
clone. The exporter cannot fix this, because no public commit exists when it runs, and the
import commit cannot name itself. So the public history is lineage, cherry-pick, import and
then a small stamp commit, which:

- stamps `RIGHT-NOW-VERIFIED-AT` with the import commit's SHA;
- adds the banner line "RIGHT NOW reflects the private development state at `<source>`,
  imported in `<import>`";
- points the banner's `git log <sha>..origin/main` drift command at the import;
- leaves the banner prose that names the private stamp unchanged, because it is true, and
  declares those private SHAs in a `<!-- RIGHT-NOW-IMPORTED-FROM: ... -->` marker.

The checker accepts a declared SHA only in banner prose, never in a `git log` line. It fails if
the declared SHA is a commit that this repository has, so the marker cannot hide a stale local
stamp. The private repository has no such marker, so nothing changes here. An earlier
revision stamped the import's parent instead; review rejected that, because that commit has no
HANDOFF at all. Any fresh short public `docs/dev/HANDOFF.md` written on cutover day **must** still
keep a `<!-- RIGHT-NOW-VERIFIED-AT: <private-sha> -->` marker (and a `## Background` heading) so
step 6 can stamp it; otherwise `public_cutover.py` fails closed before running `check_handoff_freshness.py`.

Exit 0 means every step above verified. Builds and the other test tiers are **not** run and
are UNMEASURED; the 2026-12-03 rehearsal ran `make build` and `make test-jit` on the same
lineage. Unit tests: [`tools/test_public_cutover.py`](../../tools/test_public_cutover.py)
(synthetic upstream, donor and source repositories over `file://`, no network).

## Limits

- Exit 0 means the listed checkers passed in the export, including the root `tools/test_*.py`
  units. The `SheepShaver/tools` units (`test-tools-ci`), builds and the other gate tiers are
  **not** run there and are UNMEASURED.
- Path mentions outside links and private commit IDs are left as they are, by maintainer
  decision: they are history, not links. The report counts the path mentions.
- Bare `#N` in code comments, scripts, JSON and every other non-Markdown file is **deliberately
  not rewritten** (lead decision on [#3646](https://github.com/khawkins98/NewSheep/issues/3646), option (a)); GitHub does not autolink them there.
  This may be revisited. Widening `[issue_refs].globs` is the switch, but the skip rules are
  Markdown rules.
- `max_issue` is fixed in the manifest so that an export needs no network. Bump it at cutover.
  A small real reference without an issue/PR word (`see #42`) stays bare.
- The only content check is `forbidden_text`. Re-scan the final export for ROM listings and other
  Apple-derived material separately ([#3646](https://github.com/khawkins98/NewSheep/issues/3646) Phase 2).
- Unit tests: [`tools/test_public_export.py`](../../tools/test_public_export.py) (synthetic
  repository fixture, run by `tools/gates.sh tools`).
