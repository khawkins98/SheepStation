"""Offline tests for the host end of the #1012 guest volume probe."""
from __future__ import annotations

import threading
from pathlib import Path

import pytest

from sse2e.disk_probe import GuestProbe, ProbeReply, ProbeUnavailable


def fake_guest(directory: Path, replies: dict[str, str], stop: threading.Event) -> None:
    """Stand in for the emulator: read `cmd`, publish the matching `ack`."""
    seen = -1
    while not stop.wait(0.01):
        try:
            line = (directory / "cmd").read_text().strip()
        except OSError:
            continue
        parts = line.split(" ", 2)
        if len(parts) < 2 or not parts[0].isdigit() or int(parts[0]) <= seen:
            continue
        seen = int(parts[0])
        body = replies.get(parts[1], "CANNOT-MEASURE unknown-verb")
        (directory / "ack").write_text(f"{seen} {parts[1]} {body}\n")


def test_call_matches_its_own_sequence_number(tmp_path: Path):
    stop = threading.Event()
    worker = threading.Thread(
        target=fake_guest, args=(tmp_path, {"ping": "pong", "list": "count=0"}, stop))
    worker.start()
    try:
        probe = GuestProbe(tmp_path)
        assert probe.ping(timeout=5.0).body == "pong"
        second = probe.call("list", 3, timeout=5.0)
        assert second.seq == 2          # a stale ack from seq 1 must not satisfy it
    finally:
        stop.set()
        worker.join()


def test_timeout_is_an_exception_not_an_empty_answer(tmp_path: Path):
    with pytest.raises(ProbeUnavailable, match="did not answer"):
        GuestProbe(tmp_path).call("list", 3, timeout=0.3)


def test_names_parses_a_listing():
    reply = ProbeReply(1, "list", "vrefnum=-3 volume='NS1012B' count=2 names=A.txt,B.txt")
    assert reply.names() == ("A.txt", "B.txt")
    assert reply.field("count") == "2"
    assert reply.field("volume") == "'NS1012B'"


def test_names_survive_spaces_in_hfs_file_names():
    """MEASURED REGRESSION: `Desktop DB` contains a space, so reading names= as a
    whitespace-delimited key=value truncated the listing to its first entry --
    and a listing that DID contain the host's file read as one that did not."""
    reply = ProbeReply(1, "list",
                       "vrefnum=-4 volume='NS1012B' count=4 "
                       "names=Desktop DB,Desktop DF,HOSTNEW.txt,README.txt")
    assert reply.names() == ("Desktop DB", "Desktop DF", "HOSTNEW.txt", "README.txt")


def test_cannot_measure_raises_rather_than_reading_as_an_empty_volume():
    """The failure this guards: 'the guest sees no files' and 'the probe could
    not find the volume' are opposite findings with the same empty tuple."""
    reply = ProbeReply(1, "list", "CANNOT-MEASURE no-mounted-volume-on-drive-3")
    assert reply.cannot_measure
    with pytest.raises(ProbeUnavailable):
        reply.names()


def test_an_empty_listing_is_still_an_empty_tuple():
    """Negative control for the case above: a real empty volume must not raise."""
    assert ProbeReply(1, "list", "vrefnum=-3 volume='X' count=0 names=").names() == ()


def test_missing_field_is_empty_not_an_exception():
    assert ProbeReply(1, "stat", "err=-43 lglen=0").field("fileref") == ""


def test_write_file_uses_a_bounded_ascii_payload(tmp_path: Path):
    stop = threading.Event()
    worker = threading.Thread(target=fake_guest, args=(
        tmp_path, {"write": "create_err=0 open_err=0 write_err=0 close_err=0 "
                            "wrote=3 expected=3"}, stop))
    worker.start()
    try:
        reply = GuestProbe(tmp_path).write_file(1, "U62.TXT", b"abc", timeout=5.0)
        assert reply.field("wrote") == "3"
    finally:
        stop.set()
        worker.join()


@pytest.mark.parametrize("payload", [b"", b"has space", b"\xff"])
def test_write_file_rejects_unrepresentable_protocol_payload(tmp_path: Path, payload: bytes):
    with pytest.raises(ValueError):
        GuestProbe(tmp_path).write_file(1, "U62.TXT", payload)


@pytest.mark.parametrize("method,args,verb,wire", [
    ("create_file", (2, "q"), "create", (2, "q")),
    ("delete_file", (1, "Unix:q"), "delete", (1, "Unix:q")),
    ("hold_fork", (2, "q", "rf"), "holdfork", (2, "q", "rf")),
    ("release_fork", ("df",), "releasefork", ("df",)),
])
def test_fork_oracle_helpers_emit_exact_protocol(tmp_path, method, args, verb, wire):
    probe = GuestProbe(tmp_path)
    observed = []
    def call(actual, *values, timeout):
        observed.append((actual, values, timeout))
        return ProbeReply(7, actual, "actual-result-fixture")
    probe.call = call
    result = getattr(probe, method)(*args, timeout=3.0)
    assert observed == [(verb, wire, 3.0)]
    assert result.body == "actual-result-fixture"


@pytest.mark.parametrize("drive,name", [(0,"q"),(32768,"q"),(True,"q"),(1,""),
    (1,"x"*32),(1,"has space"),(1,"é"),(1,"Unix:q:more"),(1,":q"),
    (1,"Unix:"),(1,".."),(1,"Unix:.."),(1,"a/b")])
def test_fork_oracle_helpers_refuse_unrepresentable_targets(tmp_path, drive, name):
    probe = GuestProbe(tmp_path)
    def forbid(*args, **kwargs):
        pytest.fail("invalid target reached command publication")
    probe.call = forbid
    for method in (probe.create_file, probe.delete_file):
        with pytest.raises(ValueError):
            method(drive, name)


def test_fork_oracle_checks_fork_and_reply_verb(tmp_path):
    probe = GuestProbe(tmp_path)
    with pytest.raises(ValueError):
        probe.hold_fork(1, "q", "both")
    with pytest.raises(ValueError):
        probe.release_fork("both")
    probe.call = lambda *a, **k: ProbeReply(1, "other", "not the requested operation")
    with pytest.raises(ProbeUnavailable, match="expected"):
        probe.delete_file(1, "q")
