"""Offline tests for the pure parts of run_g96_1_two_macs.py. No guest, ROM or disk is needed."""
from __future__ import annotations

from dataclasses import replace
from pathlib import Path
import struct

import pytest

import run_g96_1_two_macs as two


def _plans(tmp_path: Path) -> tuple[Path, two.MacPlan, two.MacPlan]:
    source = tmp_path / "source.dsk"
    source.write_bytes(b"\0" * 1024)
    plans = []
    for name in ("A", "B"):
        home = tmp_path / name
        home.mkdir()
        (home / "system.dsk").write_bytes(b"\0" * 1024)
        plans.append(two.MacPlan(name, home / "system.dsk", home / "rpc" / "endpoint", home / "ui"))
    return source, plans[0], plans[1]


def test_separate_macs_are_accepted(tmp_path: Path) -> None:
    source, a, b = _plans(tmp_path)
    assert two.check_plan(source, (a, b))["macs"] == ["A", "B"]


def test_every_negative_control_is_refused_for_its_own_reason(tmp_path: Path) -> None:
    out = two.run_controls(tmp_path / "controls")
    assert out["accepted"] == ["A", "B"]
    assert len(out["refused"]) == 7
    # A shared cause would mean most of the controls never reached the rule they name.
    assert len(set(out["refused"].values())) == 7


def test_a_control_refused_for_another_reason_does_not_count(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    def always(*_args):
        raise two.IsolationRefused("unrelated")
    monkeypatch.setattr(two, "check_plan", always)
    with pytest.raises(RuntimeError, match="refused for another reason"):
        two.run_controls(tmp_path / "controls")


def test_a_plan_check_that_accepts_everything_fails_the_controls(
        tmp_path: Path, monkeypatch: pytest.MonkeyPatch) -> None:
    monkeypatch.setattr(two, "check_plan", lambda *_args: {"macs": []})
    with pytest.raises(RuntimeError, match="negative control failed"):
        two.run_controls(tmp_path / "controls")


def _live(name: str, n: int) -> two.LiveMac:
    root = f"/slots/{n}"
    return two.LiveMac(name, 100 + n, 200 + n, f"{root}/lease", f"{root}/run", f"{root}/run",
                       f"{root}/run/prefs", f"{root}/run/.sheepshaver_nvram", f"/work/{name}.dsk",
                       (1, 50 + n), f"/work/{name}/endpoint", f"/sock/{n}", 100 + n)


def test_live_guests_must_differ_in_every_private_fact() -> None:
    a, b = _live("A", 1), _live("B", 2)
    assert two.check_live((a, b))["peer_pids_match_leases"] is True
    for field in ("lease", "rundir", "home", "prefs", "nvram", "image", "image_id", "discovery",
                  "socket"):
        with pytest.raises(two.IsolationRefused, match=f"share {field}"):
            two.check_live((a, replace(b, **{field: getattr(a, field)})))
    with pytest.raises(two.IsolationRefused, match="missing prefs"):
        two.check_live((a, replace(b, prefs="")))


def test_an_endpoint_owned_by_the_other_guest_is_refused() -> None:
    a, b = _live("A", 1), _live("B", 2)
    with pytest.raises(two.IsolationRefused, match="belongs to pid 102, lease says 101"):
        two.check_live((replace(a, peer_pid=b.emu_pid), b))


WATCH = "[CLASSIC-WATCH] hanging=1 reason=masked_dec_10s pc=0x01 msr=0x02\n"


MENU = {"control_changed": True, "hung_changed": False}


def _samples(n: int, *, dec_step: int = 0, ee: bool = False, cpu: float = 1.0,
             tick_step: int = 60) -> list[two.HangSample]:
    return [two.HangSample(float(i), "CAPTURED", 0x1000, ee, 900 + i * dec_step, 1000 + i,
                           500 + i * tick_step, i * cpu) for i in range(n)]


CONTROL = _samples(3, dec_step=150, ee=True)


def test_a_masked_spinning_guest_is_hung_even_though_ticks_advance() -> None:
    out = two.assess_hang(CONTROL, _samples(12), WATCH, MENU)
    assert (out["verdict"], out["reasons"]) == ("HUNG", [])
    # The host thread keeps writing $016A in a dead guest, so a moving counter proves no life.
    assert out["ticks_not_a_witness"] == [500, 500 + 11 * 60]


@pytest.mark.parametrize("window, log, menu, reason", [
    (_samples(12, dec_step=150), WATCH, MENU, "took a timer interrupt"),
    (_samples(12, ee=True), WATCH, MENU, "interrupts were enabled"),
    (_samples(12, cpu=0.0), WATCH, MENU, "of a core"),
    (_samples(12), "", MENU, "no standing"),
    (_samples(12), WATCH + "[CLASSIC-WATCH] hanging=0 cleared reason=dec\n", MENU, "no standing"),
    (_samples(12), WATCH, {"control_changed": True, "hung_changed": True}, "menu press"),
    (_samples(12), WATCH, {"control_changed": True}, "menu press"),
])
def test_one_healthy_sign_is_enough_to_refuse_hung(window, log, menu, reason) -> None:
    out = two.assess_hang(CONTROL, window, log, menu)
    assert out["verdict"] == "NOT_HUNG"
    assert any(reason in r for r in out["reasons"])


def test_missing_evidence_is_unmeasured_not_hung() -> None:
    lost = _samples(12)
    lost[5] = replace(lost[5], status="UNAVAILABLE", dec=None)
    stopped_printer = [replace(s, clock_us=1000) for s in _samples(12)]
    for control, window, menu in (
            (_samples(3), _samples(12), MENU), ([], _samples(12), MENU), (CONTROL, lost, MENU),
            (CONTROL, [], MENU), (CONTROL, _samples(5), MENU), (CONTROL, stopped_printer, MENU),
            (CONTROL, _samples(12), {"control_changed": False, "hung_changed": False})):
        assert two.assess_hang(control, window, WATCH, menu)["verdict"] == "UNMEASURED"


def test_a_stopped_guest_is_never_a_clean_shutdown() -> None:
    for verdict in ("HUNG", "NOT_HUNG", "UNMEASURED"):
        for code in (None, 0, 143):
            for signals in ((), ("SIGTERM",), ("SIGTERM", "SIGKILL")):
                for powerdown in (False, True):
                    out = two.classify_stopped(hang_verdict=verdict, exit_code=code,
                                               signals=signals, powerdown=powerdown)
                    assert out["clean_shutdown"] is False
                    assert out["expected"] == (verdict == "HUNG" and code is not None
                                               and bool(signals) and not powerdown)


def test_progress_must_fall_inside_a_gap_free_hang_window() -> None:
    hang = _samples(30)
    good = [{"step": "typed", "t": 5.0}, {"step": "saved", "t": 20.0}]
    assert two.progress_inside_hang(good, hang)["inside"] is True
    late = two.progress_inside_hang([*good, {"step": "shut down", "t": 31.0}], hang)
    assert (late["inside"], late["outside"]) == (False, ["shut down"])
    assert two.progress_inside_hang(good, hang[:3] + hang[20:])["inside"] is False
    assert two.progress_inside_hang([], hang)["inside"] is False


def _fork(types: list[tuple[bytes, list[int]]]) -> bytes:
    """A resource fork holding empty resources, laid out by the published format."""
    refs_at = 2 + 8 * len(types)
    table, refs = struct.pack(">H", len(types) - 1), b""
    for rtype, ids in types:
        table += struct.pack(">4sHH", rtype, len(ids) - 1, refs_at + len(refs))
        refs += b"".join(struct.pack(">hHII", i, 0xFFFF, 0, 0) for i in ids)
    body = table + refs
    fork_map = b"\0" * 24 + struct.pack(">HH", 28, 28 + len(body)) + body
    return struct.pack(">4I", 256, 260, 4, len(fork_map)) + b"\0" * 240 + b"\0" * 4 + fork_map


def test_resource_map_reads_types_and_ids() -> None:
    assert two.resource_map(_fork([(b"styl", [128]), (b"vers", [1, 2])])) == {
        "styl": [128], "vers": [1, 2]}
    assert two.resource_map(b"") == {}
    with pytest.raises(ValueError):
        two.resource_map(b"\0" * 8)
    with pytest.raises(ValueError):
        two.resource_map(struct.pack(">4I", 256, 9000, 0, 50) + b"\0" * 300)


def _item(path: str, size: int) -> dict:
    return {"path": path, "dataFork": {"size": size, "extents": [[1, 1]]}, "resourceFork": None}


def test_catalog_changes_by_path() -> None:
    out = two.catalog_changes([_item("/a", 1), _item("/b", 1), _item("/c", 1)],
                              [_item("/a", 1), _item("/b", 2), _item("/d", 1)])
    assert out == {"added": ["/d"], "removed": ["/c"], "changed": ["/b"]}


def test_launch_env_keeps_values_with_spaces() -> None:
    text = "slot=3\nenv=HOME=/tmp/run NS_ROM=/x/Mac OS ROM.rom NS_M18_DISK_ISO=/w/a.dsk\nargs=\n"
    assert two.launch_env(text) == {"HOME": "/tmp/run", "NS_ROM": "/x/Mac OS ROM.rom",
                                    "NS_M18_DISK_ISO": "/w/a.dsk"}
    assert two.launch_env("slot=3\n") == {}


def test_the_probe_patch_still_matches_the_checked_in_source() -> None:
    import run_g93_4_watchdog_spike as watchdog
    source = (watchdog.PROBE_SRC_DIR / "watchdog_probe.c").read_text(encoding="utf-8")
    patched = two.patch_probe_source(source)
    assert two.PROBE_LONG_CALL in patched and two.PROBE_STOCK_CALL not in patched
    with pytest.raises(two.Unmeasured):
        two.patch_probe_source(patched)


def test_apfs_and_lock_instruments_read_a_plain_file(tmp_path: Path) -> None:
    if two.sys.platform != "darwin":
        pytest.skip("macOS instruments")
    path = tmp_path / "x"
    path.write_bytes(b"ab" * 100_000)
    assert two.apfs_private_bytes(path) >= 200_000
    assert two.count_bytes(path, b"ba") == 99_999
    assert two.image_lock_held(path) is False
    with path.open("rb") as holder:
        two.fcntl.flock(holder, two.fcntl.LOCK_EX)
        assert two.image_lock_held(path) is True


def test_modal_windows_counts_windows_not_log_lines():
    line = "[APP] frontApp='{}' modal={} win={} title='' ticks=1\n"
    log = (line.format("SimpleText", 1, "0xa") * 3 + line.format("SimpleText", 0, "0xb")
           + line.format("Finder", 0, "0xc"))
    assert two.modal_windows(log) == [("SimpleText", "0xa")]
    assert len(two.modal_windows(log + line.format("SimpleText", 1, "0xd"))) == 2
