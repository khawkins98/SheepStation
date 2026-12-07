"""Offline tests for the #1012 writable-volume RPC vocabulary.

These pin the contract SheepStation will be built against: the outcome strings,
the three-valued mount state, and the wire encoding of a string argument. A
mistake in any of them is invisible in a live run -- it looks like a transport
failure or, worse, like a working volume reported as broken.
"""
from __future__ import annotations

import json
import itertools
import socket
import struct
from pathlib import Path

import pytest

from sse2e import volumes
from sse2e.rpc import RPC_MESSAGE_END, RPC_MESSAGE_START, RPC_TYPE_STRING, RpcError


RPC_SERVER_SOURCE = (Path(__file__).resolve().parents[2]
                     / "src/Unix/rpc_server.cpp").read_text()
ROM_PATCHES_SOURCE = (Path(__file__).resolve().parents[2]
                      / "src/rom_patches.cpp").read_text()


@pytest.fixture(autouse=True)
def reset_volume_request_ids(monkeypatch):
    monkeypatch.setattr(volumes, "_REQUEST_IDS", itertools.count(1))


def status_json(**overrides) -> str:
    payload = {
        "ok": True, "outcome": "ok", "path": "/tmp/work.img", "drive": 3,
        "os_err": 0, "was_mounted": True, "blocks": 32768,
        "volume_name": "Work Disk", "elapsed_ms": 24,
    }
    payload.update(overrides)
    return json.dumps(payload)


def test_status_round_trips_every_field():
    status = volumes.VolumeStatus.parse(status_json())
    assert status.ok and status.outcome == volumes.OUTCOME_OK
    assert status.drive == 3
    assert status.blocks == 32768
    assert status.volume_name == "Work Disk"
    assert status.elapsed_ms == 24
    assert not status.busy


def test_busy_is_its_own_outcome_not_a_generic_error():
    """B1: a file is open, the host write is refused. The UI has to be able to
    tell this from 'the attach failed', so it must not collapse into ok=False."""
    status = volumes.VolumeStatus.parse(status_json(
        ok=False, outcome=volumes.OUTCOME_BUSY, os_err=volumes.FBSY_ERR,
        error="Mac OS is using a file on this disk."))
    assert status.busy
    assert status.os_err == volumes.FBSY_ERR
    assert status.error
    # The negative control for the property above: an unrelated failure with the
    # same ok=False must NOT read as busy.
    other = volumes.VolumeStatus.parse(status_json(
        ok=False, outcome=volumes.OUTCOME_OPEN_FAILED))
    assert not other.busy


def test_already_is_success_because_attach_is_idempotent():
    status = volumes.VolumeStatus.parse(status_json(
        outcome=volumes.OUTCOME_ALREADY, request_id=7, mailbox_slot=1,
        enqueue_idle=40, dequeue_idle=41, mailbox_completed=True,
        mailbox_cleaned=True, loss_boundary="none"))
    assert status.ok and status.request_id == 7
    assert status.dequeue_idle > status.enqueue_idle
    assert status.mailbox_completed and status.mailbox_cleaned


def test_unknown_outcome_is_an_error_not_a_shrug():
    """A vocabulary drift between emulator and client must fail loudly; silently
    treating an unknown outcome as failure would hide a contract change."""
    with pytest.raises(RpcError, match="unknown outcome"):
        volumes.VolumeStatus.parse(status_json(outcome="probably-fine"))


def test_malformed_reply_is_an_error():
    with pytest.raises(RpcError, match="not JSON"):
        volumes.VolumeStatus.parse("<html>nope</html>")


def list_json(**volume_overrides) -> str:
    volume = {
        "path": "/tmp/work.img", "drive": 3, "read_only": False, "installed": True,
        "host_window": False, "blocks": 32768, "mount_state": "mounted",
        "volume_name": "Work Disk",
    }
    volume.update(volume_overrides)
    return json.dumps({"ok": True, "driver_open": True, "refnum": -96,
                       "window_refusals": 0, "volumes": [volume], "count": 1})


def test_list_reports_the_driver_and_the_volume():
    listing = volumes.VolumeList.parse(list_json())
    assert listing.driver_open and listing.refnum == -96
    entry = listing.by_path("/tmp/work.img")
    assert entry is not None and entry.mounted and entry.drive == 3


def test_cannot_measure_is_not_mounted_and_is_not_not_mounted():
    """The whole point of the third value: an unreadable VCB queue head is not
    evidence the volume failed to mount."""
    listing = volumes.VolumeList.parse(list_json(mount_state="cannot-measure"))
    entry = listing.by_path("/tmp/work.img")
    assert entry is not None
    assert not entry.mounted
    assert entry.mount_state == "cannot-measure"
    # Positive control for the same accessor.
    mounted = volumes.VolumeList.parse(list_json()).by_path("/tmp/work.img")
    assert mounted is not None and mounted.mounted


def test_unknown_mount_state_is_an_error():
    with pytest.raises(RpcError, match="unknown mount_state"):
        volumes.VolumeList.parse(list_json(mount_state="probably-mounted"))


def test_missing_volume_answers_none_rather_than_raising():
    assert volumes.VolumeList.parse(list_json()).by_path("/tmp/other.img") is None


def test_string_argument_length_excludes_the_terminator():
    """rpc_message_recv_string() allocates length+1 and terminates the string
    itself. Counting a NUL here would leave a byte unread and desynchronise the
    connection for every later message."""
    encoded = volumes._string_arg("/tmp/a.img")           # noqa: SLF001
    tag, length = struct.unpack_from("!2i", encoded)
    assert tag == RPC_TYPE_STRING
    assert length == len(b"/tmp/a.img")
    assert encoded[8:] == b"/tmp/a.img"


def test_window_open_frame_is_start_method_string_request_id_end():
    frame = (struct.pack("!2i", RPC_MESSAGE_START, volumes.METHOD_VOLUME_WINDOW_OPEN)
             + volumes._string_arg("/tmp/a.img")          # noqa: SLF001
             + struct.pack("!2i", volumes.RPC_TYPE_INT32, 9)
             + struct.pack("!i", RPC_MESSAGE_END))
    start, method = struct.unpack_from("!2i", frame)
    assert start == RPC_MESSAGE_START
    assert method == 35
    assert struct.unpack_from("!i", frame, len(frame) - 4)[0] == RPC_MESSAGE_END


VOLUME_HANDLER_CASES = (
    ("attach", volumes.METHOD_VOLUME_ATTACH, "NsVolumeRequestAttach", True),
    ("detach", volumes.METHOD_VOLUME_DETACH, "NsVolumeRequestDetach", False),
    ("window_open", volumes.METHOD_VOLUME_WINDOW_OPEN, "NsVolumeRequestWindowOpen", False),
    ("window_close", volumes.METHOD_VOLUME_WINDOW_CLOSE, "NsVolumeRequestWindowClose", False),
)


def volume_request_frame(method: int, request_id: int, attach: bool) -> bytes:
    frame = (struct.pack("!2i", RPC_MESSAGE_START, method)
             + volumes._string_arg("/tmp/control.img"))  # noqa: SLF001
    if attach:
        frame += struct.pack("!2i", volumes.RPC_TYPE_INT32, 0)
    return (frame + struct.pack("!2i", volumes.RPC_TYPE_INT32, request_id)
            + struct.pack("!i", RPC_MESSAGE_END))


def decode_volume_request_frame(frame: bytes, attach: bool) -> tuple[int, str, int]:
    """Decode a production-shaped frame for an independent wire-layout control.

    This helper does not execute the compiled C++ RPC handler.  Handler effects
    remain live-UNMEASURED; the source controls below establish only the bounded
    admission-path ordering that keeps invalid IDs above NsVolumeRequest*.
    """
    start, method, string_type, length = struct.unpack_from("!4i", frame)
    assert start == RPC_MESSAGE_START and string_type == RPC_TYPE_STRING
    offset = 16 + length
    if attach:
        read_only_type, _read_only = struct.unpack_from("!2i", frame, offset)
        assert read_only_type == volumes.RPC_TYPE_INT32
        offset += 8
    request_type, request_id, end = struct.unpack_from("!3i", frame, offset)
    assert request_type == volumes.RPC_TYPE_INT32 and end == RPC_MESSAGE_END
    assert offset + 12 == len(frame)
    return method, frame[16:16 + length].decode(), request_id


@pytest.mark.parametrize("name,method,request_call,attach", VOLUME_HANDLER_CASES)
@pytest.mark.parametrize("request_id", [0, -1])
def test_volume_handler_source_rejects_nonpositive_id_before_request_call(
        name, method, request_call, attach, request_id):
    decoded_method, path, decoded_id = decode_volume_request_frame(
        volume_request_frame(method, request_id, attach), attach)
    assert (decoded_method, path, decoded_id) == (
        method, "/tmp/control.img", request_id)

    marker = f"static int ns_rpc_handle_volume_{name}"
    body = RPC_SERVER_SOURCE.split(marker, 1)[1].split("\n}\n", 1)[0]
    guard = body.index("if (request_id <= 0)")
    assert body.index("free(path);", guard) < body.index("return RPC_ERROR_MESSAGE_ARGUMENT_MISMATCH;", guard)
    request_offset = body.index(request_call)
    assert guard < request_offset
    assert body.count(request_call) == 1


@pytest.mark.parametrize("name,method,request_call,attach", VOLUME_HANDLER_CASES)
def test_volume_handler_source_keeps_each_request_call_after_positive_guard(
        name, method, request_call, attach):
    decoded_method, path, request_id = decode_volume_request_frame(
        volume_request_frame(method, 17, attach), attach)
    assert (decoded_method, path, request_id) == (method, "/tmp/control.img", 17)
    body = RPC_SERVER_SOURCE.split(
        f"static int ns_rpc_handle_volume_{name}", 1)[1].split("\n}\n", 1)[0]
    assert body.index("if (request_id <= 0)") < body.index(request_call)


def test_volume_mailbox_source_guard_precedes_lock_and_slot_publication():
    body = ROM_PATCHES_SOURCE.split("static void ns_vol_request(", 1)[1].split("\n}\n", 1)[0]
    guard = body.index("if (request_id == 0)")
    assert guard < body.index("pthread_mutex_lock(&ns_vol_mutex)")
    assert guard < body.index("req.in_use = true")
    assert guard < body.index("req.ready = true")


def test_method_numbers_match_the_emulator_header():
    """These are the wire contract; a renumbering that only lands on one side
    produces an argument-mismatch, not a compile error."""
    assert (volumes.METHOD_OPTICAL_INSERT, volumes.METHOD_OPTICAL_EJECT) == (27, 28)
    assert (volumes.METHOD_VOLUME_ATTACH, volumes.METHOD_VOLUME_DETACH,
            volumes.METHOD_VOLUME_WINDOW_OPEN, volumes.METHOD_VOLUME_WINDOW_CLOSE,
            volumes.METHOD_VOLUME_LIST) == (33, 34, 35, 36, 37)


class ScriptedSocket:
    def __init__(self, reply: bytes = b"", timeout_on_recv: bool = False):
        self.reply = bytearray(reply)
        self.timeout_on_recv = timeout_on_recv
        self.timeout = 1.5
        self.closed = False
        self.sent = b""

    def gettimeout(self):
        return self.timeout

    def settimeout(self, value):
        self.timeout = value

    def sendall(self, data):
        self.sent += data

    def recv(self, size):
        if self.timeout_on_recv:
            raise socket.timeout("deterministic timeout")
        data = bytes(self.reply[:size])
        del self.reply[:size]
        return data

    def close(self):
        self.closed = True


def framed_string(payload: str) -> bytes:
    encoded = payload.encode()
    return (struct.pack("!3i", volumes.RPC_MESSAGE_REPLY,
                        volumes.RPC_TYPE_STRING, len(encoded)) + encoded
            + struct.pack("!2i", volumes.RPC_MESSAGE_END, volumes.RPC_MESSAGE_ACK))


def test_exact_already_frame_is_received_and_decoded_once():
    sock = ScriptedSocket(framed_string(status_json(
        outcome="already", drive=9, request_id=1, mailbox_slot=2,
        enqueue_idle=100, dequeue_idle=101, mailbox_completed=True,
        mailbox_cleaned=True, loss_boundary="none")))
    status = volumes.attach(volumes.RpcClient(sock), "/tmp/work.img")
    assert status.outcome == "already" and status.drive == 9
    assert status.request_id == 1 and not sock.reply
    assert sock.timeout == 1.5 and not sock.closed


@pytest.mark.parametrize("request_id", [True, 1.0, 1.9, "1", None, 0, -1])
def test_malformed_request_id_closes_stream_without_consuming_later_exact_reply(request_id):
    malformed = framed_string(status_json(outcome="already", request_id=request_id))
    valid = framed_string(status_json(outcome="already", request_id=1))
    sock = ScriptedSocket(malformed + valid)
    with pytest.raises(RpcError, match="connection closed.*no retry.*cannot be correlated"):
        volumes.attach(volumes.RpcClient(sock), "/tmp/work.img")
    assert sock.closed and bytes(sock.reply) == valid


def test_missing_request_id_closes_stream_without_consuming_later_exact_reply():
    malformed = framed_string(status_json(outcome="already"))
    valid = framed_string(status_json(outcome="already", request_id=1))
    sock = ScriptedSocket(malformed + valid)
    with pytest.raises(RpcError, match="connection closed.*no retry.*cannot be correlated"):
        volumes.attach(volumes.RpcClient(sock), "/tmp/work.img")
    assert sock.closed and bytes(sock.reply) == valid


def test_timeout_closes_only_the_poisoned_connection_without_retry():
    sock = ScriptedSocket(timeout_on_recv=True)
    with pytest.raises(RpcError, match="waiting-reply-marker.*no retry"):
        volumes.attach(volumes.RpcClient(sock), "/tmp/work.img")
    assert sock.closed
    assert sock.sent.count(struct.pack("!2i", RPC_MESSAGE_START,
                                       volumes.METHOD_VOLUME_ATTACH)) == 1


def test_partial_protocol_failure_closes_poisoned_connection_without_retry():
    sock = ScriptedSocket(struct.pack("!i", volumes.RPC_MESSAGE_REPLY))
    with pytest.raises(RpcError, match="waiting-reply-marker.*connection closed.*no retry"):
        volumes.attach(volumes.RpcClient(sock), "/tmp/work.img")
    assert sock.closed
    assert sock.sent.count(struct.pack("!2i", RPC_MESSAGE_START,
                                       volumes.METHOD_VOLUME_ATTACH)) == 1


def lifecycle_line(phase, *, slot=1, enqueue=40, dequeue=41,
                   ready=0, done=0, abandoned=0, detail=""):
    suffix = (f" outcome={detail}" if phase == "frame-ready" and detail
              else f" rc={detail}" if phase == "frame-send" and detail else "")
    return (f"[DISK-VOL-RPC] request=44 slot={slot} phase={phase} "
            f"enqueue_idle={enqueue} dequeue_idle={dequeue} ready={ready} "
            f"done={done} abandoned={abandoned}{suffix}")


def normal_events(*frames):
    return [
        lifecycle_line("enqueued", dequeue=0, ready=1),
        lifecycle_line("idle-owned"),
        lifecycle_line("completed", done=1),
        lifecycle_line("caller-cleanup", done=1),
        *frames,
    ]


@pytest.mark.parametrize(("lines", "client_complete", "expected"), [
    ([lifecycle_line("enqueued", dequeue=0, ready=1),
      lifecycle_line("cancelled-before-service", dequeue=0)], False,
     volumes.LOSS_NOT_SERVICED),
    (normal_events(), False, volumes.LOSS_SERVICED_NO_FRAME),
    (normal_events(lifecycle_line("frame-ready", detail="timeout"),
                   lifecycle_line("frame-send", detail="0")),
     False, volumes.LOSS_SERVICED_NO_FRAME),
    (normal_events(lifecycle_line("frame-ready", detail="already"),
                   lifecycle_line("frame-send", detail="0")),
     False, volumes.LOSS_REPLY_LOST),
    (normal_events(lifecycle_line("frame-ready", detail="already"),
                   lifecycle_line("frame-send", detail="0")),
     True, "none"),
    (normal_events(lifecycle_line("frame-send", detail="0"),
                   lifecycle_line("frame-send", detail="0")),
     False, volumes.LOSS_INCONCLUSIVE),
    (normal_events(lifecycle_line("frame-send", detail="0"),
                   lifecycle_line("frame-ready", detail="already")),
     False, volumes.LOSS_INCONCLUSIVE),
])
def test_lifecycle_three_way_truth_table(lines, client_complete, expected):
    assert volumes.classify_lifecycle("\n".join(lines), 44, client_complete) == expected


def test_lifecycle_classifier_rejects_missing_idle_liveness():
    text = "\n".join([
        "[DISK-VOL-RPC] request=44 slot=1 phase=enqueued",
        "[DISK-VOL-RPC] request=44 phase=completed",
        "[DISK-VOL-RPC] request=44 phase=frame-send rc=0",
    ])
    assert volumes.classify_lifecycle(text, 44, False) == volumes.LOSS_INCONCLUSIVE


@pytest.mark.parametrize("request_id", [True, 44.0, "44", None, 0, -1])
def test_lifecycle_classifier_rejects_non_positive_or_non_integer_request(request_id):
    lines = normal_events(lifecycle_line("frame-ready", detail="already"),
                          lifecycle_line("frame-send", detail="0"))
    assert volumes.classify_lifecycle("\n".join(lines), request_id, False) == volumes.LOSS_INCONCLUSIVE


@pytest.mark.parametrize("slot", [-1, 4, 999, "true", '"1"', "1.0"])
def test_lifecycle_classifier_rejects_impossible_or_non_integer_slot(slot):
    lines = [lifecycle_line("enqueued", slot=slot, dequeue=0, ready=1),
             lifecycle_line("idle-owned", slot=slot),
             lifecycle_line("completed", slot=slot, done=1),
             lifecycle_line("caller-cleanup", slot=slot, done=1),
             lifecycle_line("frame-ready", slot=slot, detail="already"),
             lifecycle_line("frame-send", slot=slot, detail="0")]
    assert volumes.classify_lifecycle("\n".join(lines), 44, False) == volumes.LOSS_INCONCLUSIVE


@pytest.mark.parametrize("slot", range(volumes.NS_VOL_SLOTS))
def test_lifecycle_classifier_accepts_each_real_mailbox_slot(slot):
    lines = [lifecycle_line("enqueued", slot=slot, dequeue=0, ready=1),
             lifecycle_line("idle-owned", slot=slot),
             lifecycle_line("completed", slot=slot, done=1),
             lifecycle_line("caller-cleanup", slot=slot, done=1),
             lifecycle_line("frame-ready", slot=slot, detail="already"),
             lifecycle_line("frame-send", slot=slot, detail="0")]
    assert volumes.classify_lifecycle("\n".join(lines), 44, False) == volumes.LOSS_REPLY_LOST


@pytest.mark.parametrize("lines", [
    normal_events(lifecycle_line("frame-ready", detail="already"),
                  lifecycle_line("frame-send", detail="0"))[:2]
    + [lifecycle_line("completed", slot=2, done=1),
       lifecycle_line("caller-cleanup", done=1)],
    [lifecycle_line("enqueued", dequeue=0, ready=1),
     lifecycle_line("idle-owned", enqueue=40, dequeue=40),
     lifecycle_line("completed", enqueue=40, dequeue=40, done=1),
     lifecycle_line("caller-cleanup", enqueue=40, dequeue=40, done=1)],
    normal_events(lifecycle_line("frame-ready", detail="already"),
                  lifecycle_line("frame-send", detail="0"))
    + [lifecycle_line("caller-cleanup", done=1)],
])
def test_lifecycle_classifier_rejects_wrong_duplicate_or_nonmonotonic_ownership(lines):
    assert volumes.classify_lifecycle("\n".join(lines), 44, False) == volumes.LOSS_INCONCLUSIVE


def test_duplicate_frame_cannot_satisfy_later_request_or_consume_valid_reply():
    stale = framed_string(status_json(outcome="already", request_id=1))
    valid = framed_string(status_json(outcome="already", request_id=2))
    sock = ScriptedSocket(stale + stale + valid)
    client = volumes.RpcClient(sock)
    assert volumes.attach(client, "/tmp/work.img").request_id == 1
    second = volumes.attach(client, "/tmp/work.img")
    assert second.request_id == 2 and not sock.reply
    assert client._volume_rejected_request_ids == (1,)  # noqa: SLF001


def test_optical_eject_frames_method_28_and_parses_json():
    sock = ScriptedSocket(framed_string('{"ok":true,"present":false,"generation":2}'))
    reply = volumes.optical_eject(volumes.RpcClient(sock))
    assert reply == {"ok": True, "present": False, "generation": 2}
    assert sock.sent == struct.pack("!3i", RPC_MESSAGE_START, volumes.METHOD_OPTICAL_EJECT, volumes.RPC_MESSAGE_END)
