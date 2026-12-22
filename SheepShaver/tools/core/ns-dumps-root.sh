#!/bin/bash
# ns-dumps-root.sh — shell side of the developer dumps-root resolver (#3646).
#
# Source it, then call `ns_dumps_root [--create]`; or run it directly to print the root.
#
# WHY: shell tools used to default to the maintainer's shared dumps folder. The one
# resolver is SheepShaver/tools/sheeplib/dumps.py (env NS_DUMPS_DIR, then the [dirs] dumps key
# in ~/.config/sheep/assets.toml, then ~/Library/Application Support/SheepStation-dev/dumps).
# This wrapper only shells out to it, so shell and Python callers can never disagree, and it
# has no fallback of its own: if the resolver fails, the caller gets a non-zero status and no
# path rather than a guessed one.

_NS_TOOLS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[[ -d "$_NS_TOOLS_DIR/sheeplib" ]] || _NS_TOOLS_DIR="$(cd "$_NS_TOOLS_DIR/.." && pwd)"
_NS_DUMPS_ROOT_PY="$_NS_TOOLS_DIR/sheeplib/dumps.py"

ns_dumps_root() {
    # No shell fast path, even for NS_DUMPS_DIR: padding, blank values, `~user` and trailing
    # slashes must normalise exactly as dumps.py does, and one implementation guarantees it.
    python3 "$_NS_DUMPS_ROOT_PY" "$@"
}

if [ "${BASH_SOURCE[0]}" = "$0" ]; then
    ns_dumps_root "$@"
fi
