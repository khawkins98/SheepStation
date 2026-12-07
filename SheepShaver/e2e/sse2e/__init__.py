"""SheepShaver end-to-end VNC test harness."""
# Offline-suite tripwire: a no-op unless NS_E2E_OFFLINE=1, which only the e2e unit-test
# conftest sets. Installing it here covers a runner that the offline suite re-executes as a
# child process, where the parent's monkeypatches no longer apply. See sse2e/offline_guard.py.
from . import offline_guard as _offline_guard

_offline_guard.install()
