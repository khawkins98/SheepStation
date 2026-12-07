"""Announced expected failures for named e2e gates (shared by the Photoshop and AppleWorks smokes).

An expected failure is announced, never rescored (docs/TESTING.md "Variations currently expected
to fail"). Nothing here changes a verdict or an exit code: a FAIL still exits nonzero. The outcome
words follow the jit-test QUARANTINE lane: xfail = still fails as predicted, xpass = passed (go check
the tracker), inconclusive / no-verdict = the run said nothing about the prediction.
"""

from __future__ import annotations

import json
from pathlib import Path

BANNER_RULE = "!" * 76


def outcome(verdict: object) -> str:
    """Name how a verdict relates to the registered prediction.

    Only FAIL and PASS are guest verdicts. INCONCLUSIVE (an observation or lease refusal) and a
    missing verdict (a setup refusal before the guest ran) say nothing about the prediction.
    """
    return {"FAIL": "xfail", "PASS": "xpass",
            "INCONCLUSIVE": "inconclusive"}.get(str(verdict), "no-verdict")


def _url_lines(expected: dict[str, object]) -> list[str]:
    """The tracker link line, only when the registration carries a URL.

    WHY: a tracker in the private development archive is cited as plain text with no ``url``
    (#3646), because public users cannot open it and issue numbers do not carry over; printing
    a link they cannot follow is worse than none.
    """
    url = expected.get("url")
    return [f"!!   {url}"] if url else []


def banner(expected: dict[str, object], *, target: str, when: str,
           verdict: object = None, code: int | None = None) -> str:
    """Return the loud, grep-able expected-failure banner for one run edge."""
    tracker = expected["tracker"]
    blockers = " and ".join(str(item) for item in expected["blockers"])
    # Integration can land before its named lifecycle qualifies (#2058).
    # An empty blocker list keeps the prediction/stamp, but must not invent an
    # upstream dependency or print "until lands". Nonempty registrations retain
    # their existing wording; this affects presentation, never the verdict.
    waiting = (f"This test is expected to FAIL on current main until {blockers} "
               f"{'land' if len(expected['blockers']) > 1 else 'lands'}."
               if blockers else
               f"Expected-failure registration retained pending {tracker}'s lifecycle qualification.")
    lines = [BANNER_RULE]
    if when == "start":
        lines += [
            f"!! EXPECTED TO FAIL: {target}",
            f"!! {waiting}",
            f"!! A FAIL here is not a new regression signal. Tracker: {tracker}",
            *_url_lines(expected),
            "!! The verdict and exit code are still measured and reported unchanged.",
        ]
    else:
        result = outcome(verdict)
        if result == "xfail":
            lines.append(f"!! EXPECTED FAILURE (xfail): verdict=FAIL exit={code}, "
                         f"as predicted by {tracker}.")
            residual = (f"Still blocked on {blockers}." if blockers else
                        f"Still awaiting lifecycle qualification under {tracker}.")
            lines.append(f"!! {residual} Read the FAIL reason above "
                         "anyway: a new failure shape is still news.")
        elif result == "xpass":
            lines.append(f"!! UNEXPECTED PASS (xpass): verdict=PASS exit={code}. "
                         f"Check {tracker}'s exit criteria.")
            lines.append("!! One PASS does not meet them; the tracker asks for a "
                         "pre-registered run set.")
        else:
            lines.append(f"!! NO PREDICTION CHECKED ({result}): verdict={verdict} "
                         f"exit={code}. Expected to FAIL per {tracker},")
            lines.append("!! but this run ended without a guest PASS/FAIL verdict, so "
                         "it neither confirms nor refutes that.")
        lines += _url_lines(expected)
    lines.append(BANNER_RULE)
    return "\n".join(lines)


def stamp_result(result_json: Path, expected: dict[str, object]) -> str | None:
    """Add ``expected_failure`` (with its derived ``outcome``) to an existing result.json.

    Returns the verdict read from the file, or None when there is no readable result. The verdict
    itself is never touched.
    """
    try:
        result = json.loads(result_json.read_text())
    except (OSError, ValueError):
        return None
    if not isinstance(result, dict):
        return None
    stamped = dict(expected)
    stamped["outcome"] = outcome(result.get("verdict"))
    result["expected_failure"] = stamped
    result_json.write_text(json.dumps(result, indent=2, sort_keys=True) + "\n")
    return result.get("verdict")
