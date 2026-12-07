#!/usr/bin/env bash
# Fails when a user-facing string literal says "VM" instead of "Mac".
#
# The product says Mac. The interface still says VM in labels, ARIA strings and
# Rust errors that reach toasts through `${err}` interpolation. The vocabulary
# sweep is the LAST item in the IA sequencing because it touches every file the
# other items edit -- so this gate lands first and the count may only shrink.
#
# Matches ANY non-comment mention, not only double-quoted literals. The first version scanned
# quoted strings alone and reported ZERO while this app's UI prose -- which lives almost entirely
# inside backtick template literals -- still said VM in 22 places. An instrument certifies what
# it measured, and that one measured the wrong thing.
#
# `\bVMs?\b` is case-sensitive on purpose: it matches the WORD, so `vmId`, `vms` and
# `VmProfile` are untouched identifiers rather than false positives.
#
# Deliberately scoped, so the number means something:
#   - comments are not user-facing
#   - test files and Rust `#[cfg(test)]` blocks are not user-facing
#   - filesystem paths are exempt: the library directory is literally
#     .../SheepStation/VMs on disk, and renaming it is a data migration
#   - NewSheep log markers such as [NW-VM-SHADOW], [XLATE] VM-SHADOW (#2871), and [VM-STATE] (#1897) are exempt: they are
#     matched and quoted verbatim from the emulator's log, so renaming them here breaks detection
#
# See docs/archive/2026-09-freeze/docs/superpowers/specs/2026-08-15-siliconsheep-information-architecture-design.md, 3.3
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$here"

baseline_file="test/vocabulary-baseline.txt"
tmp="$(mktemp)"
trap 'rm -f "$tmp"' EXIT

# Everything after `#[cfg(test)]` in a Rust file is test code. Drop it, then drop
# comment lines, then pull the string literals that still say VM.
scan() {
  local file="$1"
  awk '/^#\[cfg\(test\)\]/ { exit } { print FILENAME ":" FNR ":" $0 }' "$file"
}

{
  find src -name '*.ts' ! -name '*.test.ts' -print0 | xargs -0 -I{} awk '{ print FILENAME ":" FNR ":" $0 }' {}
  find src-tauri/src -name '*.rs' -print0 | xargs -0 -I{} sh -c 'awk "/^#\\[cfg\\(test\\)\\]/ { exit } { print FILENAME \":\" FNR \":\" \$0 }" "$1"' _ {}
} \
  | grep -vE '^[^:]+:[0-9]+: *(\*|//|/\*)' \
  | grep -E '\bVMs?\b' \
  | grep -v 'SheepStation/VMs' \
  | grep -v '\[NW-VM-' \
  | grep -v '\[XLATE\] VM-SHADOW' \
  | grep -v '\[VM-STATE\]' \
  | grep -v '"VMs"' \
  | sort > "$tmp" || true
# `|| true` is load-bearing: under `set -o pipefail` a grep that matches nothing returns 1,
# so the pipeline failed and the script aborted -- SILENTLY, before printing anything -- at
# exactly the moment the sweep succeeded and there was nothing left to find. A gate that
# breaks when it passes is worse than no gate.

count="$(wc -l < "$tmp" | tr -d ' ')"
baseline="$(tr -d ' \n' < "$baseline_file")"

if [ "$count" -gt "$baseline" ]; then
  echo "check:vocabulary FAILED: $count user-facing 'VM' literals, baseline $baseline." >&2
  echo "The count may only shrink. Say 'Mac'." >&2
  cat "$tmp" >&2
  exit 1
fi

if [ "$count" -lt "$baseline" ]; then
  echo "check:vocabulary: $count literals, down from $baseline." >&2
  echo "Lower the baseline in $baseline_file to $count in this commit." >&2
  exit 1
fi

echo "check:vocabulary: $count user-facing 'VM' literals (at baseline)."
