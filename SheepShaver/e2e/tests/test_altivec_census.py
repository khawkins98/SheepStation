"""Offline unit tests for ``sse2e.altivec_census``."""
from __future__ import annotations

from sse2e import altivec_census


def test_parse_altivec_census_full_phases_deltas_and_unique_pcs():
    log = "\n".join(
        [
            "[ALTIVEC-CENSUS] armed version=1 pid=101",
            "[ALTIVEC-CENSUS] phase=ready epoch=0 bridge_total=1000 altivec_total=100 "
            "explicit=40 implicit=10 native_forced=50 unknown_op4=0 distinct_forms=3",
            "[ALTIVEC-CENSUS] top rank=1 form=lvx route=native-forced encoding=31/103 "
            "hits=50 pct_altivec=50.0 pct_bridge=5.0 first_pc=500f507c",
            "[ALTIVEC-CENSUS] phase=shutdown-request epoch=0 bridge_total=5000 altivec_total=600 "
            "explicit=240 implicit=60 native_forced=300 unknown_op4=2 distinct_forms=4",
            "[ALTIVEC-CENSUS] top rank=1 form=vmladduhm route=explicit encoding=4/34 "
            "hits=400 pct_altivec=66.7 pct_bridge=8.0 first_pc=3f975e18",
            "[ALTIVEC-CENSUS] top rank=2 form=lvx route=native-forced encoding=31/103 "
            "hits=200 pct_altivec=33.3 pct_bridge=4.0 first_pc=500f507c",
        ]
    )
    parsed = altivec_census.parse_altivec_census(log)
    assert parsed["armed"] is True
    assert parsed["unknown_op4"] == 2
    assert parsed["delta_ready_to_shutdown"] == {
        "bridge_total": 4000,
        "altivec_total": 500,
        "explicit": 200,
        "implicit": 50,
        "native_forced": 250,
    }
    assert parsed["unique_first_pcs"] == ["3f975e18", "500f507c"]
    assert [f["form"] for f in parsed["top_forms"]] == ["vmladduhm", "lvx"]
    assert parsed["top_forms"][0]["pct_altivec"] == 66.7


def test_parse_altivec_census_empty_and_ready_only_fallback():
    empty = altivec_census.parse_altivec_census("[READY] desktop settled\n")
    assert empty == {
        "armed": False,
        "ready": None,
        "shutdown": None,
        "delta_ready_to_shutdown": None,
        "unknown_op4": None,
        "top_forms": [],
        "unique_first_pcs": [],
    }

    ready_only = "\n".join(
        [
            "[ALTIVEC-CENSUS] armed version=1 pid=9",
            "[ALTIVEC-CENSUS] phase=ready bridge_total=200 altivec_total=20 unknown_op4=1",
            "[ALTIVEC-CENSUS] top rank=1 form=vaddfp route=explicit encoding=4/10 hits=20 first_pc=12345678",
        ]
    )
    parsed = altivec_census.parse_altivec_census(ready_only)
    assert parsed["armed"] is True
    assert parsed["shutdown"] is None
    assert parsed["delta_ready_to_shutdown"] is None
    assert parsed["unknown_op4"] == 1
    assert parsed["unique_first_pcs"] == ["12345678"]
    assert parsed["top_forms"][0]["form"] == "vaddfp"
