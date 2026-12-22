"""SheepShaver end-to-end console test harness."""
# Offline-suite tripwire: a no-op unless NS_E2E_OFFLINE=1, which only the e2e unit-test
# conftest sets. Installing it here covers a runner that the offline suite re-executes as a
# child process, where the parent's monkeypatches no longer apply. See sse2e/offline_guard.py.
from pathlib import Path
import sys

_TOOLS_DIR = Path(__file__).resolve().parents[2] / "tools"
for _tools_sub in (
    _TOOLS_DIR / "tests",
    _TOOLS_DIR / "diagnostics",
    _TOOLS_DIR / "qemu_oracle",
    _TOOLS_DIR / "core",
    _TOOLS_DIR,
):
    if _tools_sub.is_dir() and str(_tools_sub) not in sys.path:
        sys.path.insert(0, str(_tools_sub))

from . import offline_guard as _offline_guard

_offline_guard.install()
