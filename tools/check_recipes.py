#!/usr/bin/env python3
"""Assert documented boot recipes and profiles against the tree. Offline, zero boots.

WHY (technical).  A boot recipe is a hand-written env list in a Markdown file, and a boot
profile is a hand-written ENV= line.  Nothing connects either to the controls the tree
actually implements, so a control can be renamed, removed, or misspelled and the recipe
goes on publishing it.  The only consumer that would notice is a 900-second boot on a
quiet host, which is the scarcest resource in this campaign.

WHY (plain).  Every hour spent finding out that a recipe is wrong by running it is an
hour that a file comparison could have spent instead.

WHAT THIS CATCHES.  A recipe or profile naming an NS_* control that does not exist in the
tree's own catalogue: renames, typos, deletions.  That is the class where the answer is
knowable offline and unambiguous.

⛔ WHAT THIS DOES NOT CATCH, stated so nobody mistakes a pass for coverage:
  * A recipe that names only real controls but is missing one it NEEDS.  That is the
    #1714 class (#1704's fix merged default-off and FINDER-VM-ON-RECIPE.md section 1.3
    was never updated to arm it, so runs were censored at 337 s).  Catching it
    mechanically needs a declaration of "this recipe requires this gate", and every
    declaration site can itself go stale.  ⚠ instruments.yaml is the least-rotting
    candidate because CI already forces a record for every new NS_*; its optional
    #1605 off-state metadata is retained by regeneration, but it is not a recipe
    requirement contract.  This tool deliberately does not infer one.
  * A correct recipe that a particular RUN departed from (most evidence runs pass their
    own ad-hoc --env list).  Only an in-band receipt catches that.
  * A gate armed with a malformed value, or arming that silently failed.

So a PASS here means "every name is real", NOT "this recipe is correct" and NOT "this
recipe is complete".
"""

from __future__ import annotations

import re
import sys
from pathlib import Path

RECORDS = Path("SheepShaver/docs/diagnostics/instruments.yaml")
PROFILE_DIR = Path("SheepShaver/tools/boot-profiles")
RECIPES = [
    Path("docs/newworld-boot/FINDER-VM-ON-RECIPE.md"),
    Path("docs/newworld-boot/FINDER-BASELINE-RECIPE.md"),
]

NAME = re.compile(r'^  - name: "([^"]+)"', re.M)
# --env NS_FOO=bar / --env NS_FOO (inside a recipe's fenced block)
RECIPE_ENV = re.compile(r"--env\s+(NS_[A-Z0-9_]+)")
# ENV='NS_A=1 NS_B=0' and UNSET='NS_C' in a profile
PROFILE_ENV = re.compile(r"^(?:ENV|UNSET)='([^']*)'", re.M)
BARE_NS = re.compile(r"\b(NS_[A-Z0-9_]+)\b")


def known_controls(root: Path) -> set[str]:
    text = (root / RECORDS).read_text(encoding="utf8")
    return set(NAME.findall(text))


def main() -> int:
    root = Path(".").resolve()
    if not (root / RECORDS).exists():
        print(f"check_recipes: {RECORDS} not found; run from the repo root", file=sys.stderr)
        return 1
    known = known_controls(root)
    if not known:
        # An empty domain has ABSTAINED, it has not passed (gate_abstention_prints_pass).
        print("check_recipes: REFUSED -- the catalogue parsed to 0 controls, so every "
              "name would trivially be 'unknown'. This is a non-measurement, not a pass.",
              file=sys.stderr)
        return 1

    problems: list[str] = []
    checked = 0

    for recipe in RECIPES:
        p = root / recipe
        if not p.exists():
            problems.append(f"{recipe}: listed here but missing from the tree")
            continue
        for name in sorted(set(RECIPE_ENV.findall(p.read_text(encoding="utf8")))):
            checked += 1
            if name not in known:
                problems.append(f"{recipe}: --env {name} is not a control in {RECORDS.name}")

    for prof in sorted((root / PROFILE_DIR).glob("*.profile")):
        rel = prof.relative_to(root)
        for block in PROFILE_ENV.findall(prof.read_text(encoding="utf8")):
            for name in sorted(set(BARE_NS.findall(block))):
                checked += 1
                if name not in known:
                    problems.append(f"{rel}: {name} is not a control in {RECORDS.name}")

    if checked == 0:
        print("check_recipes: REFUSED -- 0 names inspected across "
              f"{len(RECIPES)} recipes and {PROFILE_DIR}. An empty domain has abstained, "
              "not passed.", file=sys.stderr)
        return 1

    if problems:
        for line in problems:
            print(f"check_recipes: {line}", file=sys.stderr)
        print(f"check_recipes: FAIL -- {len(problems)} of {checked} names inspected are "
              "not controls in the catalogue.", file=sys.stderr)
        return 1

    print(f"check_recipes: {checked} NS_* names across {len(RECIPES)} recipes and "
          f"{len(list((root / PROFILE_DIR).glob('*.profile')))} profiles all name real "
          f"controls ({len(known)} in the catalogue).")
    print("  NOT checked: whether a recipe is MISSING a gate it needs (the #1714 class), "
          "whether a run departed from its recipe, or whether arming succeeded.")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
