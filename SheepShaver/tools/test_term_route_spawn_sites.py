#!/usr/bin/env python3
"""Placement check for the #2958 SIGTERM route's posix_spawn-based child sites.

With the route installed, SIGTERM is blocked on every emulator thread. fork() children are
unblocked by the route's pthread_atfork handler, but libc's system() and popen() spawn through
posix_spawn, which runs no atfork handler and keeps the caller's mask. Every such call in a
source that is linked into the emulator must therefore sit inside an NsTermRouteChildScope
(src/include/ns_term_route.h); otherwise its child ignores a process-group SIGTERM.

LIMIT: a text check. It finds `system(` / `popen(` call tokens outside comments and requires the
scope name within the few lines above. It does not prove the scope's braces enclose the call,
and it covers only the scanned files. A new spawn API (NSTask, a direct posix_spawn) is not
detected and needs its own review.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "SheepShaver" / "src"

# Sources linked into the macOS emulator that can spawn processes. The MacOSX launcher files
# are only those configure.ac's PREFSSRC links (prefs_macosx.mm, VMSettingsController.mm).
SCANNED = [
    ROOT / "shared" / "Unix" / "sys_unix.cpp",
    ROOT / "shared" / "Unix" / "ether_unix.cpp",
    ROOT / "shared" / "Unix" / "serial_unix.cpp",
    SRC / "Unix" / "main_unix.cpp",
    SRC / "MacOSX" / "prefs_macosx.mm",
    SRC / "MacOSX" / "Launcher" / "VMSettingsController.mm",
]

# The sites pinned today, so a removed or moved site is noticed too.
EXPECTED_SCOPED = {
    ("sys_unix.cpp", "system"): 2,
    ("main_unix.cpp", "popen"): 1,
    ("VMSettingsController.mm", "system"): 1,
}

CALL = re.compile(r"(?<![\w.>])(system|popen)\s*\(")
LOOKBACK = 6


def _strip_comments(text: str) -> list[str]:
    text = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), text, flags=re.S)
    return [re.sub(r"//.*", "", line) for line in text.splitlines()]


class TermRouteSpawnSites(unittest.TestCase):
    def test_every_posix_spawn_call_is_scoped(self):
        found = {}
        unscoped = []
        for path in SCANNED:
            self.assertTrue(path.exists(), path)
            lines = _strip_comments(path.read_text(encoding="utf-8", errors="replace"))
            for i, line in enumerate(lines):
                for m in CALL.finditer(line):
                    window = "\n".join(lines[max(0, i - LOOKBACK):i + 1])
                    key = (path.name, m.group(1))
                    found[key] = found.get(key, 0) + 1
                    if "NsTermRouteChildScope" not in window:
                        unscoped.append(f"{path.name}:{i + 1}: {line.strip()}")
        self.assertEqual(unscoped, [], "system()/popen() without NsTermRouteChildScope")
        self.assertEqual(found, EXPECTED_SCOPED)


if __name__ == "__main__":
    unittest.main()
