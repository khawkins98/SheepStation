"""The gate that would have caught #988 reproducing on a shipped profile.

The lifecycle criterion asserted `[input] mouse capture=ON/OFF source=rpc` -- that the host
window can grab and release the pointer -- and never that host motion MOVES the guest cursor.
Those are different claims, and the gap was not hypothetical: the matched 9.0.4 profile passed
its automated lifecycle 5/5 while a human found the pointer frozen at the boot origin on the
same binary. Every automated run exercised capture; none moved anything.

These tests pin the contract in both directions, because a one-sided version of this gate is
worse than none: the emulator's census prints FROZEN whenever nothing was delivered, so a gate
that accepted a bare census reading would fail every run that forgot to inject, and a gate that
ignored delivery would pass a frozen pointer as long as the trace was off.
"""
import sys
from pathlib import Path

import pytest

E2E = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(E2E))

import run_newworld  # noqa: E402

MOVED = ("[CURSOR-LM] samples=679620 unreadable=141 "
         "MTemp x=[15..518] y=[10..389] MOVED | "
         "RawMouse x=[15..518] y=[10..389] MOVED | CrsrNew values seen=01")
FROZEN = ("[CURSOR-LM] samples=679620 unreadable=141 "
          "MTemp x=[0..15] y=[0..15] FROZEN | "
          "RawMouse x=[0..15] y=[0..15] FROZEN | CrsrNew values seen=01")
DELIVERED = ("[MOTION] n=153 valid=153 segments=2 raw=(7787.5,1421.7) "
             "moved=(148,110) invalid=0")
DELIVERED_NONE_VALID = "[MOTION] n=9 valid=0 segments=1 moved=(0,0) invalid=9"


def test_delivered_motion_that_moves_the_guest_passes():
    assert run_newworld.pointer_motion_error(f"{DELIVERED}\n{MOVED}\n") is None


def test_delivered_motion_with_a_frozen_guest_is_the_defect():
    error = run_newworld.pointer_motion_error(f"{DELIVERED}\n{FROZEN}\n")
    assert error is not None
    assert "FROZEN" in error
    assert "153" in error          # names what was delivered, so the reading is attributable
    assert "INCONCLUSIVE" not in error   # this is a measured failure, not an unexercised one


def test_frozen_without_delivery_is_inconclusive_not_a_failure():
    """#988's control printed FROZEN having injected nothing through a missing VNC listener.

    Reporting that as the defect is how a day gets spent on a working component.
    """
    error = run_newworld.pointer_motion_error(FROZEN)
    assert error is not None
    assert "INCONCLUSIVE" in error
    assert "NS_INPUT_MOTION_TRACE" in error


def test_moved_without_delivery_is_also_inconclusive():
    """Symmetry matters: an unattributed MOVED must not be banked as a pass either."""
    error = run_newworld.pointer_motion_error(MOVED)
    assert error is not None
    assert "INCONCLUSIVE" in error


def test_events_seen_but_none_valid_is_inconclusive():
    error = run_newworld.pointer_motion_error(f"{DELIVERED_NONE_VALID}\n{FROZEN}\n")
    assert error is not None
    assert "INCONCLUSIVE" in error
    assert "0 valid" in error


def test_absent_census_is_inconclusive():
    error = run_newworld.pointer_motion_error(f"{DELIVERED}\n[READY] desktop settled\n")
    assert error is not None
    assert "INCONCLUSIVE" in error
    assert "NS_M18_CURSOR_LOWMEM_TRACE" in error


def test_unreadable_low_memory_is_inconclusive():
    text = f"{DELIVERED}\n[CURSOR-LM] NO VALID SAMPLES (4941 unreadable reads)\n"
    error = run_newworld.pointer_motion_error(text)
    assert error is not None
    assert "INCONCLUSIVE" in error


def test_not_required_is_silent():
    """Profiles that do not opt in must be unaffected, including their frozen runs."""
    assert run_newworld.pointer_motion_error(FROZEN, required=False) is None
    assert run_newworld.pointer_motion_error("", required=False) is None


def test_the_gate_refuses_a_boot_settle_as_motion():
    """The emulator owns the >64px span rule; the harness must not re-derive or soften it.

    A boot-time (0,0)->(15,15) convergence is exactly what the naive min!=max version of
    this check accepted, so pin that a census the emulator called FROZEN is never a pass.
    """
    settle = ("[CURSOR-LM] samples=1000 unreadable=0 MTemp x=[0..15] y=[0..15] FROZEN | "
              "RawMouse x=[0..15] y=[0..15] FROZEN | CrsrNew values seen=01")
    assert run_newworld.pointer_motion_error(f"{DELIVERED}\n{settle}\n") is not None


@pytest.mark.parametrize("delivered,expect_pass", [(0, False), (3, False), (4, True), (6, True)])
def test_sweep_floor_requires_most_targets(delivered, expect_pass):
    """A sweep that barely ran is not a sweep; the floor is part of the contract."""
    assert (delivered >= run_newworld.POINTER_SWEEP_MIN) is expect_pass


def test_sweep_legs_all_exceed_the_emulator_span():
    """Every leg must clear 64px, or a 'successful' sweep could still read as a settle."""
    targets = run_newworld.POINTER_SWEEP_TARGETS
    assert len(targets) >= run_newworld.POINTER_SWEEP_MIN
    spans = [max(abs(b[0] - a[0]), abs(b[1] - a[1])) for a, b in zip(targets, targets[1:])]
    assert all(span > 64 for span in spans), spans


def test_sweep_counts_delivery_and_does_not_raise_on_a_dead_client():
    """A partial sweep is data: it must reach the verdict as a count, not as an exception."""
    class DeadVnc:
        def move(self, x, y, settle=0.0):
            raise ConnectionRefusedError("no listener")

    assert run_newworld.sweep_pointer(DeadVnc()) == 0

    class FlakyVnc:
        def __init__(self):
            self.calls = 0

        def move(self, x, y, settle=0.0):
            self.calls += 1
            if self.calls % 2 == 0:
                raise TimeoutError("dropped")

    assert run_newworld.sweep_pointer(FlakyVnc()) == 3


# --- regressions found by running the gate against a real log, not by reasoning about it ---

ABSOLUTE_DELIVERY = ("[MOTION] absolute path: sent x=[80.0..520.0] y=[60.0..380.0] "
                     "-> guest cursor reached x=[15..517] y=[15..380] over 7 valid samples")
NO_GRABBED = "[MOTION] no grabbed-path motion recorded (ungrabbed motion events seen: 6)"


def test_the_last_census_decides_not_the_first():
    """The tracer prints a RUNNING census; the early ones read FROZEN by construction.

    Measured, not theorised: taking the first match produced a FROZEN verdict on a run whose
    atexit census said "BOTH MOVED -- the OS cursor layer is live". A gate that reads the
    first sample condemns every healthy run, and a wrong FAIL is as costly as a wrong PASS.
    """
    text = "\n".join([
        "[CURSOR-LM] samples=5000 unreadable=0 MTemp x=[0..15] y=[0..15] FROZEN | "
        "RawMouse x=[0..15] y=[0..15] FROZEN | CrsrNew values seen=01",
        ABSOLUTE_DELIVERY,
        "[CURSOR-LM] samples=255000 unreadable=195 MTemp x=[0..517] y=[0..380] MOVED | "
        "RawMouse x=[0..517] y=[0..380] MOVED | CrsrNew values seen=01",
    ])
    assert run_newworld.pointer_motion_error(text) is None


def test_a_run_that_moves_then_is_never_re_censused_still_fails_on_the_last_reading():
    text = "\n".join([
        "[CURSOR-LM] samples=5000 unreadable=0 MTemp x=[0..517] y=[0..380] MOVED | "
        "RawMouse x=[0..517] y=[0..380] MOVED | CrsrNew values seen=01",
        DELIVERED,
        FROZEN,
    ])
    assert run_newworld.pointer_motion_error(text) is not None


def test_absolute_path_delivery_is_accepted_as_proof():
    """The harness drives the ABSOLUTE (VNC) path, which emits no grabbed n=/valid= line.

    Keying only on the grabbed line would make this gate return INCONCLUSIVE on every run it
    actually performs -- a gate that can never pass is indistinguishable from no gate at all.
    """
    moved = ("[CURSOR-LM] samples=255000 unreadable=195 MTemp x=[0..517] y=[0..380] MOVED | "
             "RawMouse x=[0..517] y=[0..380] MOVED | CrsrNew values seen=01")
    text = f"{NO_GRABBED}\n{ABSOLUTE_DELIVERY}\n{moved}\n"
    assert run_newworld.pointer_motion_error(text) is None


def test_absolute_delivery_with_a_frozen_guest_is_still_the_defect():
    text = f"{NO_GRABBED}\n{ABSOLUTE_DELIVERY}\n{FROZEN}\n"
    error = run_newworld.pointer_motion_error(text)
    assert error is not None
    assert "FROZEN" in error and "INCONCLUSIVE" not in error


def test_ungrabbed_events_without_the_absolute_summary_are_not_delivery():
    """'Events seen' is not 'events delivered' -- the summary line is the attributable one."""
    error = run_newworld.pointer_motion_error(f"{NO_GRABBED}\n{FROZEN}\n")
    assert error is not None
    assert "INCONCLUSIVE" in error


STARVED_ABSOLUTE = ("[MOTION] absolute path: sent x=[80.0..520.0] y=[60.0..380.0] "
                    "-> guest cursor NEVER OBSERVED (0 valid samples; the guest-cursor feed "
                    "never published, so no conclusion about where the cursor went can be "
                    "drawn from this run)")


def test_starved_absolute_path_is_not_reported_as_a_disabled_trace():
    """The gate must not lie about WHY it refused -- that is the failure it exists to prevent.

    Measured on a live run: the trace WAS enabled and reported 0 valid samples, but matching
    only the healthy wording made the gate say "NS_INPUT_MOTION_TRACE unset". A reviewer would
    have gone looking for a missing env var instead of a dead mouse transport.
    """
    error = run_newworld.pointer_motion_error(f"{STARVED_ABSOLUTE}\n{FROZEN}\n")
    assert error is not None
    assert "INCONCLUSIVE" in error
    assert "unset" not in error
    assert "never published" in error
    assert "mousebus adb" in error       # names the actual remedy


def test_starved_absolute_is_still_not_a_pass_even_if_the_census_says_moved():
    """Nothing was delivered, so a MOVED census in the same run is unattributable."""
    moved = ("[CURSOR-LM] samples=255000 unreadable=0 MTemp x=[0..517] y=[0..380] MOVED | "
             "RawMouse x=[0..517] y=[0..380] MOVED | CrsrNew values seen=01")
    error = run_newworld.pointer_motion_error(f"{STARVED_ABSOLUTE}\n{moved}\n")
    assert error is not None
    assert "INCONCLUSIVE" in error
