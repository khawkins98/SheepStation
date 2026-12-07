"""Contract for the input-at-failure differential (#1126/#1128).

The experiment must distinguish exact per-arm motion from cumulative range growth. A pre-sweep can
saturate run-wide bounds, so those bounds are supporting telemetry and never the verdict source.
"""
import sys
from pathlib import Path

E2E = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(E2E))

import run_input_at_failure as iaf  # noqa: E402

REACH_OK = ("[MOTION] absolute path: sent x=[80.0..520.0] y=[90.0..380.0] -> guest cursor "
            "reached x=[15..519] y=[15..380] over 6 valid samples")
REACH_TINY = ("[MOTION] absolute path: sent x=[80.0..520.0] y=[90.0..380.0] -> guest cursor "
              "reached x=[15..30] y=[15..22] over 6 valid samples")
STARVED = ("[MOTION] absolute path: sent x=[80.0..520.0] y=[90.0..380.0] -> guest cursor "
           "NEVER OBSERVED (0 valid samples; the guest-cursor feed never published)")


def test_census_reads_the_last_sample_not_the_first():
    """The cursor census is a RUNNING print; early samples read FROZEN by construction."""
    text = "\n".join([
        "[CURSOR-LM] samples=5000 MTemp x=[0..15] y=[0..15] FROZEN | rest",
        "[CURSOR-LM] samples=90000 MTemp x=[0..519] y=[0..380] MOVED | rest",
    ])
    assert iaf.span(text) == (519, 380, "MOVED")


def test_absent_census_is_none():
    assert iaf.span("[READY] desktop settled\n") is None


def test_reach_regex_reads_the_per_arm_span():
    """Cumulative growth saturates: some boots show a full-screen span BEFORE any sweep.

    Two of six runs were unusable for exactly that reason before this was wired in -- the third
    appearance of the saturation trap in one session.
    """
    m = iaf.REACH_SPAN.search(REACH_OK)
    assert m and (int(m.group(2)) - int(m.group(1))) == 504

    m = iaf.REACH_SPAN.search(REACH_TINY)
    assert m and (int(m.group(2)) - int(m.group(1))) == 15   # a boot settle, not a sweep


def test_starved_feed_has_no_reach_span():
    """'NEVER OBSERVED' is its own outcome and must not be read as a small span."""
    assert iaf.REACH_SPAN.search(STARVED) is None
    assert "NEVER OBSERVED" in STARVED


def test_sweep_legs_exceed_the_emulator_span_rule():
    """Every leg must clear the emulator's 64px CLM_MOVED_SPAN, or a real sweep reads as a settle."""
    legs = [max(abs(b[0] - a[0]), abs(b[1] - a[1]))
            for a, b in zip(iaf.SWEEP, iaf.SWEEP[1:])]
    assert legs and all(l > 64 for l in legs), legs


def test_sweep_is_not_net_zero():
    """A pattern that returns to its origin measures nothing however healthy the transport."""
    xs = [x for x, _ in iaf.SWEEP]
    ys = [y for _, y in iaf.SWEEP]
    assert max(xs) - min(xs) > 64 * 3
    assert max(ys) - min(ys) > 64 * 3


def test_exact_endpoint_motion_does_not_depend_on_saturated_span():
    assert iaf.point_moved((519, 340), (120, 90))
    assert not iaf.point_moved((519, 340), (500, 320))
