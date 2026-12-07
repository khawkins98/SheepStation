"""Pure-logic contract for the pointer transport differential (#1128).

Every rule pinned here produced a wrong answer first, on a real run, before it was
understood. They are not hypothetical edge cases.
"""
import sys
from pathlib import Path

E2E = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(E2E))

import run_pointer_transport as rpt  # noqa: E402


def census(x0, x1, y0, y1, verdict, samples=60000):
    return (f"[CURSOR-LM] samples={samples} unreadable=0 "
            f"MTemp x=[{x0}..{x1}] y=[{y0}..{y1}] {verdict} | "
            f"RawMouse x=[{x0}..{x1}] y=[{y0}..{y1}] {verdict} | CrsrNew values seen=01")


def test_span_comes_from_the_last_census_not_the_first():
    """The tracer prints a RUNNING census; early samples read FROZEN by construction.

    Reading the first one condemns every healthy run -- measured, not theorised.
    """
    text = "\n".join([
        census(0, 15, 0, 15, "FROZEN", samples=5000),
        census(0, 533, 0, 360, "MOVED", samples=70000),
    ])
    assert rpt.census_span(text) == (533, 360, "MOVED")


def test_absent_census_is_none_rather_than_a_zero_span():
    assert rpt.census_span("[READY] desktop settled\n") is None


def test_an_arm_is_judged_by_GROWTH_not_by_the_cumulative_verdict():
    """This is what makes an arm attributable.

    The verdict is cumulative: once ANY arm moves the cursor, every later reading says
    MOVED regardless of what that later arm did. Comparing spans across the arm is the
    only way to ask what THIS arm contributed.
    """
    before = (533, 360, "MOVED")
    after_a_dead_arm = (533, 380, "MOVED")     # verdict still MOVED, but +20 px is noise
    assert rpt.arm_moved(before, after_a_dead_arm) is False

    after_a_live_arm = (533, 500, "MOVED")     # +140 px on y
    assert rpt.arm_moved(before, after_a_live_arm) is True


def test_a_boot_settle_is_not_motion():
    """The (0,0)->(15,15) convergence must never read as a sweep."""
    assert rpt.arm_moved((0, 0, "FROZEN"), (15, 15, "FROZEN")) is False


def test_first_arm_falls_back_to_the_verdict_when_there_is_no_baseline():
    assert rpt.arm_moved(None, (533, 360, "MOVED")) is True
    assert rpt.arm_moved(None, (15, 15, "FROZEN")) is False
    assert rpt.arm_moved(None, None) is False


def test_the_relative_sweep_is_not_net_zero():
    """A pattern that alternates direction sums to zero displacement.

    The first version of this harness cycled (+40,+30),(+40,-30),(-40,+30),(-40,-30),
    which nets (0,0) every four events: the cursor jiggles and returns, and the census
    reads ~19 px of travel however healthy the transport is. That was reported as
    "96% of motion lost" before the arithmetic was checked.
    """
    dx, dy = rpt.RELATIVE_LEG
    assert dx > 0 and dy > 0, "every leg must drive one direction"
    total_x = dx * rpt.RELATIVE_LEGS
    total_y = dy * rpt.RELATIVE_LEGS
    # Guest consumes ~4.24 units per pixel (#416); the sweep must clear the 64 px span
    # by a wide margin even after that transform and the +/-63 per-report clamp.
    assert total_x / 4.24 > 64 * 3, total_x
    assert total_y / 4.24 > 64, total_y


def test_absolute_targets_span_the_screen():
    xs = [x for x, _ in rpt.ABSOLUTE_TARGETS]
    ys = [y for _, y in rpt.ABSOLUTE_TARGETS]
    assert max(xs) - min(xs) > 64 * 3
    assert max(ys) - min(ys) > 64 * 3


# --- the trap the harness caught in itself, on a live run ---------------------------

ABS_OK = ("[MOTION] absolute path: sent x=[80.0..500.0] y=[90.0..380.0] -> guest cursor "
          "reached x=[81..533] y=[90..380] over 5 valid samples")
ABS_STARVED = ("[MOTION] absolute path: sent x=[80.0..520.0] y=[60.0..380.0] -> guest cursor "
               "NEVER OBSERVED (0 valid samples; the guest-cursor feed never published)")


def test_growth_saturates_so_a_later_arm_needs_its_own_instrument():
    """Once an arm sweeps the screen, no later arm can widen the span.

    Measured: the first version judged both arms by growth and reported "ABSOLUTE DID
    NOT move the guest" after the relative arm had already covered 533x360 -- a healthy
    transport called dead because the ruler had run out.
    """
    saturated = (533, 360, "MOVED")
    assert rpt.arm_moved(saturated, (533, 380, "MOVED")) is False   # the false negative
    ok, note = rpt.absolute_arm_reach(ABS_OK)                       # per-arm instrument
    assert ok is True and "x-span 452" in note


def test_starved_absolute_is_distinct_from_a_small_span():
    ok, note = rpt.absolute_arm_reach(ABS_STARVED)
    assert ok is False
    assert "never published" in note


def test_absent_absolute_summary_is_not_a_pass():
    ok, note = rpt.absolute_arm_reach("[READY] desktop settled\n")
    assert ok is False and "no absolute-path summary" in note


def test_absolute_arm_rejects_a_boot_settle_sized_reach():
    tiny = ("[MOTION] absolute path: sent x=[0.0..10.0] y=[0.0..10.0] -> guest cursor "
            "reached x=[15..34] y=[15..22] over 5 valid samples")
    ok, _ = rpt.absolute_arm_reach(tiny)
    assert ok is False
