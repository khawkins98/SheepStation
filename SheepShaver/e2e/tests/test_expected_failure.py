"""sse2e.expected_failure: announce, never rescore (#2058, #1898)."""
from __future__ import annotations

import json

from sse2e import expected_failure

EXPECTED = {"tracker": "#9999", "url": "https://example.invalid/9999",
            "blockers": ["#1", "#2"], "since": "2026-10-02"}


def test_outcome_words():
    assert expected_failure.outcome("FAIL") == "xfail"
    assert expected_failure.outcome("PASS") == "xpass"
    assert expected_failure.outcome("INCONCLUSIVE") == "inconclusive"
    assert expected_failure.outcome(None) == "no-verdict"


def test_banner_names_the_target_and_blockers():
    start = expected_failure.banner(EXPECTED, target="make e2e-thing (Thing)", when="start")
    assert "!! EXPECTED TO FAIL: make e2e-thing (Thing)" in start
    assert "until #1 and #2 land." in start
    one = expected_failure.banner({**EXPECTED, "blockers": ["#1"]}, target="t", when="start")
    assert "until #1 lands." in one
    end = expected_failure.banner(EXPECTED, target="x", when="end", verdict="FAIL", code=1)
    assert "EXPECTED FAILURE (xfail): verdict=FAIL exit=1" in end


def test_banner_without_url_prints_no_link_line():
    # A private-archive tracker is cited as plain text with no "url" (#3646).
    plain = {key: value for key, value in EXPECTED.items() if key != "url"}
    for when, extra in (("start", {}), ("end", {"verdict": "FAIL", "code": 1}),
                        ("end", {"verdict": "PASS", "code": 0}), ("end", {"verdict": None})):
        text = expected_failure.banner(plain, target="t", when=when, **extra)
        assert "#9999" in text
        assert "http" not in text
        assert not any(line.startswith("!!   ") for line in text.splitlines())
    with_url = expected_failure.banner(EXPECTED, target="t", when="start")
    assert "!!   https://example.invalid/9999" in with_url


def test_empty_blockers_name_qualification_without_inventing_a_dependency(tmp_path):
    expected = {**EXPECTED, "blockers": []}
    start = expected_failure.banner(expected, target="t", when="start")
    assert "pending #9999's lifecycle qualification" in start
    assert "until " not in start
    end = expected_failure.banner(expected, target="t", when="end", verdict="FAIL", code=1)
    assert "EXPECTED FAILURE (xfail): verdict=FAIL exit=1" in end
    assert "awaiting lifecycle qualification under #9999" in end
    assert "Still blocked on" not in end
    path = tmp_path / "result.json"
    path.write_text(json.dumps({"verdict": "FAIL", "error": "count mismatch"}))
    assert expected_failure.stamp_result(path, expected) == "FAIL"
    result = json.loads(path.read_text())
    assert result["verdict"] == "FAIL" and result["error"] == "count mismatch"
    assert result["expected_failure"]["blockers"] == []
    assert result["expected_failure"]["outcome"] == "xfail"


def test_stamp_result_adds_outcome_and_keeps_the_verdict(tmp_path):
    path = tmp_path / "result.json"
    path.write_text(json.dumps({"verdict": "FAIL", "reason": "r"}))
    assert expected_failure.stamp_result(path, EXPECTED) == "FAIL"
    result = json.loads(path.read_text())
    assert result["verdict"] == "FAIL"
    assert result["expected_failure"]["outcome"] == "xfail"
    assert result["expected_failure"]["tracker"] == "#9999"


def test_stamp_result_refuses_missing_or_malformed_files(tmp_path):
    assert expected_failure.stamp_result(tmp_path / "absent.json", EXPECTED) is None
    bad = tmp_path / "bad.json"
    bad.write_text("not json")
    assert expected_failure.stamp_result(bad, EXPECTED) is None
    assert bad.read_text() == "not json"


def test_appleworks_registry_is_retired_after_paced_lifecycle_passed():
    # #2058: the residual failure was harness typing overflowing the ADB key ring.
    # The paced lane passes, so a FAIL is a real regression, not an expected one.
    from run_appleworks_smoke import EXPECTED_FAILURE
    assert EXPECTED_FAILURE is None
