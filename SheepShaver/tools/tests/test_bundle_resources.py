"""Regression test for #1007: the packaged app must ship every file the
Software Library (`sheep stage`, `sheep catalog`) touches at runtime.

The bug that prompted this test: `tauri.conf.json`'s bundle resources listed
`sheeplib/*.py` but not `sheeplib/*.json`, so `catalog-seed.json` never
shipped -- "Software Library" was completely non-functional in the built
`.app`. The native HFS+ helper is likewise loaded by path, so its bundle entry
is part of the product contract rather than an optional development tool.

This test does not build the app or touch the real bundle -- it statically
checks that every relative path the stage/catalog code path is known to load
(see `_REQUIRED_RELATIVE_PATHS` below) is covered by some entry in
`tauri.conf.json`'s `bundle.resources` map, either as a literal path or a
`*`-glob. If a new file is added to the stage/catalog path and not added
here AND to tauri.conf.json, this test fails loudly instead of shipping a
silently-broken feature.

Run: python3 -m unittest test_bundle_resources  (from SheepShaver/tools/)
"""

from __future__ import annotations

import fnmatch
import json
import unittest
from pathlib import Path

TOOLS_DIR = Path(__file__).resolve().parents[1]
REPO_ROOT = TOOLS_DIR.parents[1]
TAURI_CONF = REPO_ROOT / "SheepStation" / "src-tauri" / "tauri.conf.json"

# Every file, relative to SheepShaver/tools/, that `sheep stage` or
# `sheep catalog` (the two subcommands the packaged app's Rust backend
# actually invokes -- see main.rs's run_sheep_json("stage"/"catalog", ...))
# loads at runtime. Keep this in sync with software_stage.py's own
# `_normalizer_source_paths()` (which enumerates the same set for cache
# fingerprinting) and catalog.py's `_SEED_MANIFEST`.
_REQUIRED_RELATIVE_PATHS = [
    "core/sheep",
    "core/apm.py",
    "core/ata_driver.py",
    "core/native-hfsplus.py",
    "sheeplib/software_stage.py",
    "sheeplib/media.py",
    "sheeplib/catalog.py",
    "sheeplib/catalog-seed.json",
]


def _load_resource_source_patterns() -> list[str]:
    """Return the source-side glob/literal patterns from tauri.conf.json's
    bundle.resources map (the keys, e.g. "../../SheepShaver/tools/sheep" or
    "../../SheepShaver/tools/sheeplib/*.py"), normalized to be relative to
    SheepShaver/tools/ the same way _REQUIRED_RELATIVE_PATHS is."""
    conf = json.loads(TAURI_CONF.read_text())
    resources = conf["bundle"]["resources"]
    prefix = "../../SheepShaver/tools/"
    patterns = []
    for src in resources:
        if src.startswith(prefix):
            patterns.append(src[len(prefix):])
    return patterns


def _covered(relative_path: str, patterns: list[str]) -> bool:
    return any(fnmatch.fnmatch(relative_path, pattern) for pattern in patterns)


class BundleResourcesCoverStagingAndCatalogTest(unittest.TestCase):
    def setUp(self) -> None:
        if not TAURI_CONF.exists():
            self.skipTest(f"tauri.conf.json not found at {TAURI_CONF}")
        self.patterns = _load_resource_source_patterns()

    def test_every_required_path_is_bundled(self) -> None:
        missing = [p for p in _REQUIRED_RELATIVE_PATHS if not _covered(p, self.patterns)]
        self.assertEqual(
            missing, [],
            "tauri.conf.json bundle.resources does not cover: " + ", ".join(missing) +
            " -- these are loaded at runtime by 'sheep stage'/'sheep catalog' and their "
            "absence makes the Software Library non-functional in the packaged app "
            "(this is exactly how #1007 shipped broken: catalog-seed.json and "
            "the staging helper were both missing from this list).")

    def test_required_paths_exist_on_disk(self) -> None:
        """Sanity check the list above against reality, so a future rename
        of one of these files can't leave a stale, always-passing entry."""
        for rel in _REQUIRED_RELATIVE_PATHS:
            self.assertTrue((TOOLS_DIR / rel).exists(), f"{rel} does not exist under {TOOLS_DIR}")


if __name__ == "__main__":
    unittest.main()
