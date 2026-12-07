"""#2959 Cuda/ADB tail near-miss witness: parsed, reported, never scored."""
import run_installed_target_check as check
from sse2e import adb_tail

# Verbatim exit lines from the 2026-11-12 evidence (lead-20261112-wp5-c2-sprg): S-off is a clean
# Power-key shutdown, S-on the stalled one (pre-#2959 binary, so no attn= fields).
CLEAN = "\n".join([
    "[CUDA-TAIL] checked=4 in_tail=0 stolen=0 opens=66 closed=read:66/tx:0 open=0 "
    "in_tail_pkts=- stolen_pkts=- deferred=0",
    "[ADB-TAIL] summary checked=4 dequeue_before_retire=0 retired_without_dispatch=0 "
    "in_tail_posts=0 arm=retired:4/outstanding:1 outstanding_now=0 last_pkt=4 gate=on "
    "deferred=0 deferred_pending=0 retire_timeouts=0 max_streak=0",
])
STALLED = "\n".join([
    "[CUDA-STALL] transport wedged: state=2 out=0/5 sr=7F treq=1 in=0 ier_ready=1 pkts=2 "
    "polls=18374 sr_reads=621",
    "[CUDA-TAIL] checked=2 in_tail=1 stolen=0 opens=54 closed=read:54/tx:0 open=0 "
    "in_tail_pkts=2 stolen_pkts=- deferred=0",
    "[ADB-TAIL] summary checked=2 dequeue_before_retire=1 retired_without_dispatch=0 "
    "in_tail_posts=1 arm=retired:1/outstanding:1 outstanding_now=0 last_pkt=2 gate=on "
    "deferred=0 deferred_pending=0 retire_timeouts=0 max_streak=0",
])
# A post-#2959 line: one in-tail post, announced at the tail read (survived).
SURVIVED_CUDA = ("[CUDA-TAIL] checked=2 in_tail=1 stolen=0 opens=4 closed=read:4/tx:0 open=0 "
                 "in_tail_pkts=2 stolen_pkts=- deferred=0 "
                 "attn=deferred:1/read:1/superseded:0/timeout:0 attn_mode=deferred "
                 "test_tail_polls=3")


def test_clean_boot_is_clean():
    w = adb_tail.read(CLEAN)
    assert w["status"] == "measured" and w["anomaly"] is False
    assert w["in_tail_posts"] == 0 and w["dequeue_before_retire"] == 0
    assert adb_tail.summary(w) == "adb_tail=clean"


def test_stalled_boot_reports_every_reason():
    w = adb_tail.read(STALLED)
    assert w["anomaly"] is True and w["cuda_stall"] is True
    assert w["anomaly_reasons"] == ["in_tail_posts=1", "dequeue_before_retire=1",
                                   "cuda_in_tail=1", "CUDA-STALL"]
    assert w["cuda_in_tail"] == 1 and "attn_deferred" not in w   # pre-#2959 line
    assert adb_tail.summary(w) == (
        "adb_tail=ANOMALY(in_tail_posts=1,dequeue_before_retire=1,cuda_in_tail=1,CUDA-STALL)")


def test_post_fix_fields_parse_and_survivor_is_still_reported():
    log = SURVIVED_CUDA + "\n" + STALLED.splitlines()[2]
    w = adb_tail.read(log)
    assert (w["attn_deferred"], w["attn_raised_at_read"], w["attn_timeouts"]) == (1, 1, 0)
    assert w["attn_mode"] == "deferred" and w["test_tail_polls"] == 3
    assert w["cuda_stall"] is False and w["anomaly"] is True   # a near miss is still shown


def test_missing_exit_block_is_unmeasured_not_clean():
    w = adb_tail.read("[READY] desktop settled\n")
    assert w["status"] == "unmeasured" and w["anomaly"] is False
    assert adb_tail.summary(w) == "adb_tail=unmeasured"


def test_witness_is_printed_but_never_changes_verdict_or_exit(tmp_path, capsys):
    result = {"verdict": "PASS", "reasons": [], "adb_tail": adb_tail.read(STALLED)}
    rc = check._finish(result, tmp_path, None, 0)
    out = capsys.readouterr().out
    assert rc == 0 and "INSTALLED-TARGET-CHECK: PASS" in out
    assert "adb_tail=ANOMALY(" in out
    saved = (tmp_path / "installed-target-check.json").read_text()
    assert '"dequeue_before_retire": 1' in saved


def test_device_side_in_tail_is_an_anomaly_even_when_the_bridge_saw_none():
    # K2 of the #2959 validation: the forced post was off the poll tick, so the bridge half
    # read 0 while the device counted 2 (both announced at the tail read).
    log = SURVIVED_CUDA + "\n" + CLEAN.splitlines()[1]
    w = adb_tail.read(log)
    assert w["in_tail_posts"] == 0 and w["cuda_in_tail"] == 1
    assert w["anomaly_reasons"] == ["cuda_in_tail=1"]


def test_exit_block_that_examined_no_post_is_unmeasured_not_clean():
    log = CLEAN.replace("[CUDA-TAIL] checked=4", "[CUDA-TAIL] checked=0").replace(
        "summary checked=4", "summary checked=0")
    w = adb_tail.read(log)
    assert w["status"] == "unmeasured" and w["anomaly"] is False
    assert "checked=0" in w["unmeasured_reason"]
    assert adb_tail.summary(w) == "adb_tail=unmeasured"
