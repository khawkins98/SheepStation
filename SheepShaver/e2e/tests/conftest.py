"""Suite-wide isolation for the e2e unit tests."""
import itertools
import os
import sys
import threading
import time as _real_time
import warnings
from types import SimpleNamespace

import pytest

from sse2e import offline_guard

# Set before any test module is collected, so every sse2e import in this process and in any
# child that inherits the environment installs the real-launch tripwire. Only this conftest
# sets it; the live `make e2e-*` targets never do (tests/test_offline_guard.py pins that).
os.environ[offline_guard.ENV] = "1"
offline_guard.install()


def pytest_addoption(parser):
    parser.addoption(
        "--e2e-lane",
        choices=("fast", "host", "all"),
        default="all",
        help="Select fast, host integration, or all e2e tests.",
    )


def pytest_collection_modifyitems(config, items):
    lane = config.getoption("--e2e-lane")
    if lane == "all":
        return
    kept, deselected = [], []
    for item in items:
        integration = item.get_closest_marker("host_integration") is not None
        (kept if integration == (lane == "host") else deselected).append(item)
    if deselected:
        config.hook.pytest_deselected(items=deselected)
    items[:] = kept


def pytest_report_header(config):
    lane = config.getoption("--e2e-lane")
    if lane == "fast":
        return "e2e lane: fast. Run 'make -C SheepShaver e2e-test-host-integration' for host fixtures"
    return f"e2e lane: {lane}"


def pytest_configure(config):
    if (sys.platform == "darwin" and config.getoption("--e2e-lane") == "host"
            and not hasattr(config, "workerinput")):
        config.pluginmanager.register(_RequiredHostReports())


class _RequiredHostReports:
    skipped = False

    def pytest_runtest_logreport(self, report):
        self.skipped |= report.skipped

    def pytest_collectreport(self, report):
        self.skipped |= report.skipped

    @pytest.hookimpl(tryfirst=True)
    def pytest_sessionfinish(self, session, exitstatus):
        if self.skipped and exitstatus in (pytest.ExitCode.OK, pytest.ExitCode.NO_TESTS_COLLECTED):
            # Missing prerequisites cannot certify native coverage, including
            # in callers that disabled pytest's terminal plugin.
            print("E2E-HOST: UNMEASURED (required host fixtures skipped)", file=sys.stderr)
            session.exitstatus = pytest.ExitCode.TESTS_FAILED


@pytest.hookimpl(hookwrapper=True)
def pytest_runtest_makereport(item):
    report = (yield).get_result()
    if report.duration >= 5 and not item.get_closest_marker("host_integration"):
        # A slow phase often means a fake reached a real sleep or I/O endpoint.
        # Warn because concurrent builds on a shared host also affect wall time.
        warnings.warn(pytest.PytestWarning(
            f"{item.nodeid} {report.when} took {report.duration:.2f}s; "
            "check for real waits or I/O in this offline fixture"
        ), stacklevel=1)


@pytest.fixture
def virtual_time(monkeypatch):
    """Replace a polling module's clock without changing pytest or subprocess time.

    The installing (test) thread sees pure virtual time: `monotonic()` moves only
    on virtual `sleep()`, so exact assertions on `state.now`/`state.sleeps` hold.
    WHY other threads differ (#3654): a background thread in the patched module
    may pace itself on REAL time (threading.Event.wait) while reading this clock.
    A frozen clock gave such a thread a zero interval between its own ticks -- the
    lease monitor then recorded evidence_error and a correct run returned 4 on slow
    CI runners (#3649). So every other thread sees virtual time plus the real time
    elapsed since installation: still monotonic per thread, positive across any
    real wait. Not established: cross-thread comparisons of these readings; a
    deadline computed on the test thread and checked on a worker runs early. A
    virtual sleep on the test thread while a worker is measuring also inflates that
    worker's interval (e.g. it would understate the lease monitor's CPU percent);
    no current test does both, so no monitor threshold is tested this way.
    """
    def install(module):
        state = SimpleNamespace(now=0.0, sleeps=[])
        owner = threading.get_ident()
        real_monotonic = _real_time.monotonic
        started = real_monotonic()

        def monotonic():
            if threading.get_ident() == owner:
                return state.now
            return state.now + (real_monotonic() - started)

        def sleep(seconds):
            state.sleeps.append(seconds)
            state.now += seconds

        monkeypatch.setattr(module, "time", SimpleNamespace(
            monotonic=monotonic, sleep=sleep, time=module.time.time,
        ))
        return state

    return install


@pytest.fixture(autouse=True)
def _offline_launch_guard(monkeypatch):
    """Keep NS_E2E_OFFLINE=1 for every test, even after a test that edited os.environ.

    Why: an offline test that reaches a real SheepShaver, slot wrapper or SheepStation (for
    example through a runner that re-executes itself) must refuse at once instead of booting
    a guest on a shared host. A test of the guard itself may delete the variable locally."""
    monkeypatch.setenv(offline_guard.ENV, "1")
    offline_guard.install()


@pytest.fixture(scope="session")
def _private_test_paths(tmp_path_factory):
    # xdist gives each worker a separate base. Allocate names without mkdir:
    # an individual test may actually create a lock, and the next test needs
    # an unused namespace even if the previous test failed during cleanup.
    return tmp_path_factory.mktemp("offline-isolation"), itertools.count()


@pytest.fixture(autouse=True)
def _private_host_paths(_private_test_paths, monkeypatch):
    root, sequence = _private_test_paths
    private = root / str(next(sequence))
    for key, name in (
        ("NS_BOOT_LOCK_ROOT", "exclusive"),
        ("NS_BOOT_SHARED_ROOT", "shared"),
        ("NS_GATES_LOCK_ROOT", "gates"),
        ("NS_NVRAM_CREATOR", "silicon-sheep"),
    ):
        monkeypatch.setenv(key, str(private / name))
    # Neither a live host's admission token nor its native NVRAM handoff
    # may leak into test subprocesses that shed Python monkeypatches.
    monkeypatch.delenv("NS_BOOT_ADMITTED", raising=False)
    # NS_BOOT_FLOCK_ROOT outranks the private NS_BOOT_SHARED_ROOT above in
    # ns-boot-lock.sh and ns_flock.boot_flock_root() (#62); an ambient value
    # would point tests at a real host pool.
    monkeypatch.delenv("NS_BOOT_FLOCK_ROOT", raising=False)
    monkeypatch.delenv("SHEEP_NVRAM_HANDOFF", raising=False)


@pytest.fixture(autouse=True)
def _no_ambient_hide_window(monkeypatch):
    """Clear the caller's NS_E2E_HIDE_WINDOW for every test (#3665).

    Why: agent briefs export NS_E2E_HIDE_WINDOW=1 on the host (#3658). Runner tests that
    assert the exact launch argv, or a measured launch, then saw an extra
    `--env NS_SDL_HIDE_WINDOW=1` or the measured-launch refusal and failed the offline gate.
    Tests of the hide feature itself set the variable with monkeypatch.setenv."""
    monkeypatch.delenv("NS_E2E_HIDE_WINDOW", raising=False)
