#!/usr/bin/env python3
"""Offline contracts for the 3-process / 4-epoch persistence campaign.

The campaign's shape is its evidence value, so the shape is tested without a
guest: a wrong order, a skipped observation, a rerun, a control that touched the
setting, a freeze taken at the wrong moment, or a harness kill must each resolve
to a specific exit code rather than to a quietly-adjusted run.

Also covers the QMP epoch tracker, because "the guest restarted" and "we killed
it" look identical from outside and only the event stream separates them.
"""

import dataclasses
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
from hashlib import sha256
import unittest
from pathlib import Path

E2E = Path(__file__).resolve().parents[2] / "e2e"
sys.path.insert(0, str(E2E))

from sse2e.qemu_ui import (  # noqa: E402
    EpochTracker, Exit, QmpClient, QmpError, QmpEvent, Screendump,
    ScreendumpRecorder, installer_block_backings, installer_blockstats_delta,
    installer_blockstats_snapshot, verify_qmp_request_reply_frames,
)
from run_qemu_memory_persistence import (  # noqa: E402
    ANALYZER_EXITS, ARMS, EXPECTED_EPOCHS, LIVE_CONFIRMATION, PLAN, RAW_ENDPOINTS,
    TOTAL_EPOCHS, TREE_DIRS, Arm, CampaignError, CampaignState, ProvenanceError,
    ANALYZER_PAIRS, ArmRunResult, IDENTITY_BOUNDARIES, IdentityError,
    IdentityObservationError, NoSuchProcess, Step, build_arm_evidence,
    canonical_json, canonical_qmp_events, canonical_steps, execute_campaign,
    same_artifact, check_gate, create_campaign_tree,
    file_identity, freeze_gate, publish_immutable, require_process_gone,
    require_stable_identity, run_analyzer, sample_process_identity, seal_manifest,
)

RUNNER = E2E / "run_qemu_memory_persistence.py"


def event(name: str, *, guest: bool = True, seconds: float = 1.0) -> QmpEvent:
    return QmpEvent(name=name, seconds=seconds, data={"guest": guest} if guest else {})


def drive_control(state: CampaignState, arm: Arm) -> None:
    state.begin(arm, 0)
    for step in PLAN[(arm, 0)]:
        state.observe(step)
    state.end_epoch()


class CampaignShapeCase(unittest.TestCase):
    def test_fixed_shape_is_three_processes_and_four_epochs(self):
        self.assertEqual(len(ARMS), 3)
        self.assertEqual(TOTAL_EPOCHS, 4)
        self.assertEqual(EXPECTED_EPOCHS[Arm.Q2], 2)

    def test_controls_never_touch_the_setting(self):
        """A control that set Off would not be a control."""
        for arm in (Arm.Q1A, Arm.Q1B):
            self.assertNotIn(Step.SET_OFF, PLAN[(arm, 0)])
            self.assertIn(Step.MEMORY_ON, PLAN[(arm, 0)])

    def test_full_campaign_in_order_passes(self):
        state = CampaignState()
        drive_control(state, Arm.Q1A)
        drive_control(state, Arm.Q1B)
        state.freeze(q2_tree_exists=False)
        for epoch in (0, 1):
            state.begin(Arm.Q2, epoch)
            for step in PLAN[(Arm.Q2, epoch)]:
                state.observe(step)
            state.end_epoch()
        code, reason = state.verdict()
        self.assertEqual(code, Exit.PASS)
        self.assertIn("4 guest epochs", reason)

    # -- ordering -----------------------------------------------------------

    def test_q2_before_freeze_is_rejected(self):
        state = CampaignState()
        drive_control(state, Arm.Q1A)
        drive_control(state, Arm.Q1B)
        with self.assertRaises(CampaignError) as ctx:
            state.begin(Arm.Q2, 0)
        self.assertEqual(ctx.exception.code, Exit.REJECT)
        self.assertIn("before the analyzer gate is frozen", ctx.exception.reason)

    def test_freeze_before_both_controls_is_rejected(self):
        state = CampaignState()
        drive_control(state, Arm.Q1A)
        with self.assertRaises(CampaignError) as ctx:
            state.freeze(q2_tree_exists=False)
        self.assertEqual(ctx.exception.code, Exit.REJECT)
        self.assertIn("q1b", ctx.exception.reason)

    def test_freeze_is_rejected_when_q2_already_exists(self):
        """The gate must predate the treatment, not merely precede its boot."""
        state = CampaignState()
        drive_control(state, Arm.Q1A)
        drive_control(state, Arm.Q1B)
        with self.assertRaises(CampaignError) as ctx:
            state.freeze(q2_tree_exists=True)
        self.assertEqual(ctx.exception.code, Exit.REJECT)
        self.assertIn("would not", ctx.exception.reason)

    def test_out_of_order_step_fails(self):
        state = CampaignState()
        state.begin(Arm.Q1A, 0)
        state.observe(Step.FINDER_SETTLED)
        with self.assertRaises(CampaignError) as ctx:
            state.observe(Step.SHUTDOWN)
        self.assertEqual(ctx.exception.code, Exit.FAIL)
        self.assertIn("expected c-input", ctx.exception.reason)

    def test_epoch_ending_early_is_inconclusive_not_a_failure(self):
        """An unobserved step is a gap in measurement, not a guest negative."""
        state = CampaignState()
        state.begin(Arm.Q1A, 0)
        state.observe(Step.FINDER_SETTLED)
        with self.assertRaises(CampaignError) as ctx:
            state.end_epoch()
        self.assertEqual(ctx.exception.code, Exit.INCONCLUSIVE)
        self.assertIn("unobserved steps", ctx.exception.reason)

    def test_no_rerun_of_a_completed_epoch(self):
        state = CampaignState()
        drive_control(state, Arm.Q1A)
        with self.assertRaises(CampaignError) as ctx:
            state.begin(Arm.Q1A, 0)
        self.assertEqual(ctx.exception.code, Exit.REJECT)
        # The fixed-order check subsumes the rerun: q1a cannot run twice
        # because q1b is what must come next.
        self.assertIn("fixed order violated", ctx.exception.reason)

    def test_q2_epoch1_cannot_precede_epoch0(self):
        state = CampaignState()
        drive_control(state, Arm.Q1A)
        drive_control(state, Arm.Q1B)
        state.freeze(q2_tree_exists=False)
        with self.assertRaises(CampaignError) as ctx:
            state.begin(Arm.Q2, 1)
        self.assertEqual(ctx.exception.code, Exit.REJECT)

    def test_there_is_no_q3(self):
        self.assertEqual({a.value for a in ARMS}, {"q1a", "q1b", "q2"})
        state = CampaignState()
        with self.assertRaises(ValueError):
            Arm("q3")

    def test_forced_cleanup_is_inconclusive_and_disk_inadmissible(self):
        state = CampaignState()
        drive_control(state, Arm.Q1A)
        with self.assertRaises(CampaignError) as ctx:
            state.forced_cleanup(Arm.Q1A, "SIGKILL")
        self.assertEqual(ctx.exception.code, Exit.INCONCLUSIVE)
        self.assertIn("not by the guest", ctx.exception.reason)
        self.assertFalse(state.records[Arm.Q1A].admissible)
        self.assertIn("inadmissible", state.records[Arm.Q1A].reason)

    def test_begin_while_an_epoch_is_active_is_rejected(self):
        """An unfinished epoch must never be silently overwritten."""
        state = CampaignState()
        state.begin(Arm.Q1A, 0)
        state.observe(Step.FINDER_SETTLED)
        with self.assertRaises(CampaignError) as ctx:
            state.begin(Arm.Q1B, 0)
        self.assertEqual(ctx.exception.code, Exit.REJECT)
        self.assertIn("still active", ctx.exception.reason)
        # The active epoch is untouched: its next expected step still stands.
        state.observe(Step.INPUT_LIVENESS)

    def test_arms_may_not_be_reordered(self):
        state = CampaignState()
        with self.assertRaises(CampaignError) as ctx:
            state.begin(Arm.Q1B, 0)
        self.assertEqual(ctx.exception.code, Exit.REJECT)
        self.assertIn("expected q1a epoch 0", ctx.exception.reason)

    def test_nothing_may_run_after_the_campaign_completes(self):
        state = CampaignState()
        drive_control(state, Arm.Q1A)
        drive_control(state, Arm.Q1B)
        state.freeze(q2_tree_exists=False)
        for epoch in (0, 1):
            state.begin(Arm.Q2, epoch)
            for step in PLAN[(Arm.Q2, epoch)]:
                state.observe(step)
            state.end_epoch()
        with self.assertRaises(CampaignError) as ctx:
            state.begin(Arm.Q2, 0)
        self.assertEqual(ctx.exception.code, Exit.REJECT)
        self.assertIn("campaign is complete", ctx.exception.reason)

    def test_unfrozen_campaign_never_reports_pass(self):
        state = CampaignState()
        drive_control(state, Arm.Q1A)
        drive_control(state, Arm.Q1B)
        code, reason = state.verdict()
        self.assertEqual(code, Exit.INCONCLUSIVE)
        self.assertIn("never frozen", reason)


class EpochTrackerCase(unittest.TestCase):
    """`consume` takes the CUMULATIVE stream, exactly as QmpClient.events gives it."""

    def test_guest_restart_opens_an_epoch_without_a_shutdown(self):
        tracker = EpochTracker(pid=4242, start_token="tok")
        stream = [event("RESET")]
        tracker.consume(stream)
        self.assertEqual(tracker.epochs, 2)
        self.assertFalse(tracker.shutdown_seen)
        stream.append(event("SHUTDOWN"))
        tracker.consume(stream)
        verdict = tracker.verdict(expected_epochs=2)
        self.assertTrue(verdict.admissible, verdict.reason)
        self.assertEqual(verdict.epochs, 2)

    def test_control_arm_expects_exactly_one_epoch(self):
        tracker = EpochTracker(pid=1, start_token="tok")
        tracker.consume([event("SHUTDOWN")])
        self.assertTrue(tracker.verdict(expected_epochs=1).admissible)

    def test_unexpected_extra_epoch_is_not_admissible(self):
        tracker = EpochTracker(pid=1, start_token="tok")
        tracker.consume([event("RESET"), event("SHUTDOWN")])
        verdict = tracker.verdict(expected_epochs=1)
        self.assertFalse(verdict.admissible)
        self.assertIn("observed 2", verdict.reason)

    def test_host_reset_never_increments_and_is_inadmissible(self):
        """A monitor/host reset is not guest agency. It must not buy an epoch."""
        tracker = EpochTracker(pid=1, start_token="tok")
        tracker.consume([event("RESET", guest=False), event("SHUTDOWN")])
        self.assertEqual(tracker.epochs, 1)
        verdict = tracker.verdict(expected_epochs=2)
        self.assertFalse(verdict.admissible)
        self.assertIn("RESET was not guest-initiated", verdict.reason)

    def test_host_reset_plus_guest_shutdown_cannot_yield_admissible_epoch2(self):
        """The exact forgery the campaign must refuse: a host reset dressed up
        as a restart, followed by a clean guest shutdown."""
        tracker = EpochTracker(pid=1, start_token="tok")
        tracker.consume([event("RESET", guest=False), event("SHUTDOWN", guest=True)])
        for expected in (1, 2):
            self.assertFalse(tracker.verdict(expected_epochs=expected).admissible)

    def test_reset_without_a_guest_field_is_not_agency(self):
        tracker = EpochTracker(pid=1, start_token="tok")
        tracker.consume([QmpEvent(name="RESET", seconds=1.0, data={})])
        self.assertEqual(tracker.epochs, 1)
        self.assertFalse(tracker.verdict(expected_epochs=2).admissible)

    def test_non_guest_shutdown_is_not_admissible(self):
        """A host `quit` reaches QEMU as SHUTDOWN too; only the guest flag
        separates guest agency from a harness stop."""
        tracker = EpochTracker(pid=1, start_token="tok")
        tracker.consume([event("SHUTDOWN", guest=False)])
        verdict = tracker.verdict(expected_epochs=1)
        self.assertFalse(verdict.admissible)
        self.assertIn("not guest-initiated", verdict.reason)

    def test_missing_shutdown_is_not_upgraded_to_success(self):
        tracker = EpochTracker(pid=1, start_token="tok")
        verdict = tracker.verdict(expected_epochs=1)
        self.assertFalse(verdict.admissible)
        self.assertIn("no guest-initiated SHUTDOWN", verdict.reason)

    def test_forced_cleanup_marks_the_tracker_inadmissible(self):
        tracker = EpochTracker(pid=1, start_token="tok")
        tracker.consume([event("SHUTDOWN")])
        tracker.note_forced_cleanup("SIGTERM")
        verdict = tracker.verdict(expected_epochs=1)
        self.assertFalse(verdict.admissible)
        self.assertIn("SIGTERM", verdict.reason)

    def test_two_identical_resets_are_two_epochs(self):
        """Dedup is by ingestion position, not value: two genuinely distinct
        RESETs can carry identical fields, and collapsing them loses an epoch."""
        tracker = EpochTracker(pid=1, start_token="tok")
        first, second = event("RESET"), event("RESET")
        self.assertEqual(first, second)          # value-identical on purpose
        tracker.consume([first, second])
        self.assertEqual(tracker.epochs, 3)

    def test_replaying_the_same_cumulative_stream_does_not_double_count(self):
        tracker = EpochTracker(pid=1, start_token="tok")
        stream = [event("RESET"), event("SHUTDOWN")]
        tracker.consume(stream)
        tracker.consume(stream)
        self.assertEqual(tracker.epochs, 2)

    def test_incremental_slice_with_a_differing_prefix_is_rejected(self):
        """Narrow guarantee, stated honestly: an incremental slice is caught
        only when its prefix disagrees with what was already ingested. A
        value-identical slice would still be dropped silently and surface later
        as an epoch mismatch."""
        tracker = EpochTracker(pid=1, start_token="tok")
        tracker.consume([event("RESET")])
        tracker.consume([event("SHUTDOWN")])      # wrong: not cumulative
        verdict = tracker.verdict(expected_epochs=2)
        self.assertFalse(verdict.admissible)
        self.assertIn("append-only", verdict.reason)

    def test_shrinking_stream_is_inadmissible(self):
        tracker = EpochTracker(pid=1, start_token="tok")
        tracker.consume([event("RESET"), event("SHUTDOWN")])
        tracker.consume([event("RESET")])
        self.assertFalse(tracker.verdict(expected_epochs=2).admissible)

    def test_record_carries_pid_and_start_token(self):
        tracker = EpochTracker(pid=99, start_token="abc123")
        tracker.consume([event("RESET"), event("SHUTDOWN")])
        record = tracker.as_record()
        self.assertEqual(record["pid"], 99)
        self.assertEqual(record["start_token"], "abc123")
        self.assertEqual([e["event"] for e in record["events"]],
                         ["RESET", "SHUTDOWN"])


class QmpClientCase(unittest.TestCase):
    """Drives the client against a scripted QMP endpoint, not against QEMU."""

    def setUp(self):
        self._servers: list[socket.socket] = []

    def tearDown(self):
        for server in self._servers:
            server.close()

    def _serve(self, path: Path, replies, *, echo_id: bool = True,
               raw_after_greeting: bytes | None = None,
               close_after_greeting: bool = False) -> None:
        """Serve a QMP-shaped conversation. `replies` is one entry per command."""
        server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        server.bind(str(path))
        server.listen(1)
        self._servers.append(server)

        def run() -> None:
            try:
                conn, _ = server.accept()
            except OSError:
                return
            with conn:
                conn.sendall(json.dumps({"QMP": {"version": {}}}).encode() + b"\n")
                if close_after_greeting:
                    return
                if raw_after_greeting is not None:
                    conn.recv(65536)
                    conn.sendall(raw_after_greeting)
                    return
                for reply in replies:
                    request = json.loads(conn.recv(65536).decode().splitlines()[0])
                    for event_message in reply.get("_events", []):
                        conn.sendall(json.dumps(event_message).encode() + b"\n")
                    body = dict(reply.get("body", {"return": {}}))
                    if echo_id and not reply.get("_keep_id"):
                        body.setdefault("id", request.get("id"))
                    conn.sendall(json.dumps(body).encode() + b"\n")

        threading.Thread(target=run, daemon=True).start()

    def test_negotiates_and_executes(self):
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve(sock, [{}, {"body": {"return": {"ok": 1}}}])
            with QmpClient(sock, timeout=5).connect() as client:
                self.assertEqual(
                    client.execute("screendump", filename="/dev/null"), {"ok": 1})

    def test_events_arriving_before_a_reply_are_kept(self):
        """QEMU interleaves events with replies; none may be dropped."""
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            reset = {"event": "RESET",
                     "timestamp": {"seconds": 5, "microseconds": 0},
                     "data": {"guest": True}}
            self._serve(sock, [{}, {"_events": [reset]}])
            with QmpClient(sock, timeout=5).connect() as client:
                client.execute("screendump", filename="/dev/null")
                self.assertEqual([e.name for e in client.events], ["RESET"])
                self.assertTrue(client.events[0].guest_initiated)
                self.assertEqual(
                    [(item["sequence"], item["kind"])
                     for item in client.transcript],
                    [(0, "greeting"), (1, "reply"),
                     (2, "event"), (3, "reply")])
                event_record = client.transcript[2]["message"]
                self.assertNotIn("id", event_record)
                self.assertEqual(event_record, reset)

    def test_transcript_property_does_not_expose_mutable_internal_records(self):
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve(sock, [{}])
            with QmpClient(sock, timeout=5).connect() as client:
                snapshot = client.transcript
                snapshot[0]["message"]["QMP"] = "tampered"
                self.assertIsInstance(client.transcript[0]["message"]["QMP"], dict)

    def test_command_ids_are_unique_and_monotonic(self):
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve(sock, [{}, {}, {}])
            with QmpClient(sock, timeout=5).connect() as client:
                first = client.last_command_id
                client.execute("screendump", filename="/dev/null")
                second = client.last_command_id
                client.execute("screendump", filename="/dev/null")
                third = client.last_command_id
                self.assertEqual(len({first, second, third}), 3)
                self.assertEqual(third, "cmd-3")

    def test_outbound_requests_are_separate_deep_copied_and_sealable(self):
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve(sock, [{}, {}])
            nested = {"items": [1]}
            with QmpClient(sock, timeout=5).connect() as client:
                client.execute("example", options=nested, coordinates=(3, 4))
                nested["items"].append(2)
                requests = client.requests
                self.assertEqual(
                    requests,
                    ({"sequence": 0, "id": "cmd-1",
                      "execute": "qmp_capabilities", "arguments": {}},
                     {"sequence": 1, "id": "cmd-2", "execute": "example",
                      "arguments": {"options": {"items": [1]},
                                    "coordinates": [3, 4]}}))
                self.assertEqual([r["kind"] for r in client.transcript],
                                 ["greeting", "reply", "reply"])
                sealed = client.sealed_request_record()
                sealed["requests"][0]["execute"] = "tampered"
                requests[1]["arguments"]["options"]["items"].append(9)
                self.assertEqual(client.requests[0]["execute"], "qmp_capabilities")
                self.assertEqual(client.requests[1]["arguments"]["options"]["items"],
                                 [1])

    def test_failed_send_or_reply_remains_an_unmatched_request(self):
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve_silent(sock, greeting=True)
            client = QmpClient(sock, timeout=0.2)
            with self.assertRaises(QmpError):
                client.connect()
            self.assertEqual(client.requests[0]["execute"], "qmp_capabilities")
            self.assertEqual(client.transcript[0]["kind"], "greeting")

    def test_mismatched_reply_id_fails_closed(self):
        """Accepting a stray reply would attribute one command's result to
        another; that is a protocol violation, not a result."""
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve(sock, [{}, {"body": {"return": {}, "id": "cmd-999"},
                                    "_keep_id": True}])
            with QmpClient(sock, timeout=5).connect() as client:
                with self.assertRaises(QmpError) as ctx:
                    client.execute("screendump", filename="/dev/null")
                self.assertIn("does not match", str(ctx.exception))

    def test_malformed_json_is_a_transport_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve(sock, [], raw_after_greeting=b"{not json\n")
            with self.assertRaises(QmpError) as ctx:
                QmpClient(sock, timeout=5).connect()
            self.assertIn("malformed", str(ctx.exception))

    def test_peer_close_during_negotiation_is_an_error_not_silence(self):
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve(sock, [], close_after_greeting=True)
            with self.assertRaises(QmpError) as ctx:
                QmpClient(sock, timeout=5).connect()
            # Either the read sees EOF, the send breaks first, or the kernel
            # resets the connection; all three are transport failures, and none
            # may be reported as silence. Linux surfaces the third as
            # ECONNRESET ("Connection reset by peer") where macOS gives EOF, so
            # the spelling is platform-dependent -- the REQUIREMENT (an error,
            # not silence) is not. Measured on the self-hosted x86_64 runner,
            # 2026-09-11: 'QMP socket read failed: [Errno 104] Connection reset
            # by peer'. Do NOT widen this to match a clean return; the whole
            # point is that a closed peer must raise.
            self.assertRegex(str(ctx.exception),
                             "closed by peer|send failed|reset by peer")

    def test_failed_negotiation_closes_the_socket(self):
        """A half-negotiated client must not leak its fd."""
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve(sock, [], close_after_greeting=True)
            client = QmpClient(sock, timeout=5)
            with self.assertRaises(QmpError):
                client.connect()
            self.assertIsNone(client._sock)

    def test_poll_events_treats_only_a_timeout_as_quiet(self):
        """A drain that hits a stray reply must raise, not report 'no events':
        an unreadable channel is not a quiet guest."""
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve(sock, [{}, {"body": {"return": {}}}])
            with QmpClient(sock, timeout=5).connect() as client:
                # Nothing pending: a genuine timeout is the only "quiet".
                self.assertEqual(client.poll_events(timeout=0.05), ())
                client._sock.sendall(b"")   # no-op; keep the connection live
                client.execute("screendump", filename="/dev/null")

    def test_poll_events_rejects_an_unsolicited_reply(self):
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve(sock, [], raw_after_greeting=b'{"return": {}}\n')
            client = QmpClient(sock, timeout=5)
            # Negotiation itself consumes the stray reply and fails closed.
            with self.assertRaises(QmpError):
                client.connect()

    def _serve_silent(self, path: Path, *, greeting: bool) -> None:
        """Accept, optionally greet, then say nothing at all."""
        server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        server.bind(str(path))
        server.listen(1)
        self._servers.append(server)
        held: list[socket.socket] = []

        def run() -> None:
            try:
                conn, _ = server.accept()
            except OSError:
                return
            held.append(conn)                  # keep it open, stay silent
            if greeting:
                conn.sendall(json.dumps({"QMP": {"version": {}}}).encode() + b"\n")
            threading.Event().wait(30)

        threading.Thread(target=run, daemon=True).start()

    def test_greeting_timeout_raises_rather_than_escaping_socket_timeout(self):
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve_silent(sock, greeting=False)
            client = QmpClient(sock, timeout=0.3)
            with self.assertRaises(QmpError) as ctx:
                client.connect()
            self.assertIn("timed out", str(ctx.exception))
            self.assertIsNone(client._sock)     # failed negotiation closes it

    def test_capabilities_timeout_raises_and_closes_the_socket(self):
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            self._serve_silent(sock, greeting=True)
            client = QmpClient(sock, timeout=0.3)
            with self.assertRaises(QmpError) as ctx:
                client.connect()
            self.assertIn("timed out", str(ctx.exception))
            self.assertIsNone(client._sock)

    def test_command_reply_timeout_is_a_qmp_error(self):
        """A reply that never comes is a failed observation, not silence."""
        with tempfile.TemporaryDirectory() as tmp:
            sock = Path(tmp) / "qmp.sock"
            # Greet and answer capabilities, then go quiet.
            server = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            server.bind(str(sock))
            server.listen(1)
            self._servers.append(server)

            def run() -> None:
                try:
                    conn, _ = server.accept()
                except OSError:
                    return
                conn.sendall(json.dumps({"QMP": {"version": {}}}).encode() + b"\n")
                request = json.loads(conn.recv(65536).decode().splitlines()[0])
                conn.sendall(json.dumps({"return": {}, "id": request["id"]}).encode() + b"\n")
                threading.Event().wait(30)      # never answers the next command

            threading.Thread(target=run, daemon=True).start()
            with QmpClient(sock, timeout=0.3).connect() as client:
                with self.assertRaises(QmpError) as ctx:
                    client.execute("screendump", filename="/dev/null")
                self.assertIn("timed out", str(ctx.exception))

    def test_missing_socket_is_a_transport_error_not_a_verdict(self):
        with tempfile.TemporaryDirectory() as tmp:
            with self.assertRaises(QmpError):
                QmpClient(Path(tmp) / "absent.sock", timeout=1).connect()


class QmpRequestJoinCase(unittest.TestCase):
    def setUp(self):
        self.path = Path("/campaign/run/n1-001-memory-on.ppm")
        self.requests = {
            "schema": "qmp-request-ledger/1",
            "requests": [
                {"sequence": 0, "id": "cmd-1", "execute": "qmp_capabilities",
                 "arguments": {}},
                {"sequence": 1, "id": "cmd-2", "execute": "screendump",
                 "arguments": {"filename": str(self.path)}},
            ],
        }
        self.transcript = [
            {"sequence": 0, "kind": "greeting",
             "message": {"QMP": {"version": {}}}},
            {"sequence": 1, "kind": "reply",
             "message": {"return": {}, "id": "cmd-1"}},
            {"sequence": 2, "kind": "reply",
             "message": {"return": {}, "id": "cmd-2"}},
        ]
        self.frame = Screendump(
            path=self.path, nonce="n1", seq=1, raw_sha256="a" * 64,
            normalized_sha256="b" * 64, pid=7, start_token="tok", epoch=0,
            step="memory-on", qmp_command_id="cmd-2")

    def _verify(self, *, requests=None, transcript=None, frames=None):
        return verify_qmp_request_reply_frames(
            self.requests if requests is None else requests,
            self.transcript if transcript is None else transcript,
            [self.frame] if frames is None else frames)

    def test_exact_request_reply_frame_join_passes(self):
        record = self._verify()
        self.assertEqual(record["schema"], "qmp-request-reply-frame-joins/1")
        self.assertEqual((record["requests"], record["replies"], record["frames"]),
                         (2, 2, 1))
        self.assertEqual(record["screendumps"][0]["command_id"], "cmd-2")
        self.assertEqual(record["screendumps"][0]["filename"], str(self.path))

    def test_missing_reply_is_rejected(self):
        with self.assertRaisesRegex(QmpError, "have no replies"):
            self._verify(transcript=self.transcript[:-1])

    def test_extra_unmatched_reply_is_rejected(self):
        transcript = list(self.transcript) + [
            {"sequence": 3, "kind": "reply",
             "message": {"return": {}, "id": "cmd-99"}}]
        with self.assertRaisesRegex(QmpError, "unmatched QMP reply"):
            self._verify(transcript=transcript)

    def test_unknown_inbound_record_kind_is_rejected(self):
        transcript = [dict(record) for record in self.transcript]
        transcript[0]["kind"] = "request"
        with self.assertRaisesRegex(QmpError, "unknown kind"):
            self._verify(transcript=transcript)

    def test_duplicate_request_and_reply_ids_are_rejected(self):
        duplicate_request = {"schema": "qmp-request-ledger/1",
                             "requests": [dict(r) for r in self.requests["requests"]]}
        duplicate_request["requests"][1]["id"] = "cmd-1"
        with self.assertRaisesRegex(QmpError, "duplicate QMP request"):
            self._verify(requests=duplicate_request)
        duplicate_reply = list(self.transcript) + [
            {"sequence": 3, "kind": "reply",
             "message": {"return": {}, "id": "cmd-2"}}]
        with self.assertRaisesRegex(QmpError, "duplicate QMP reply"):
            self._verify(transcript=duplicate_reply)

    def test_missing_or_duplicate_frame_is_rejected(self):
        with self.assertRaisesRegex(QmpError, "no frame receipts"):
            self._verify(frames=[])
        with self.assertRaisesRegex(QmpError, "duplicate frame receipt"):
            self._verify(frames=[self.frame, self.frame])
        with self.assertRaisesRegex(QmpError, "not a typed Screendump"):
            self._verify(frames=[{"qmp_command_id": "cmd-2"}])

    def test_frame_id_and_exact_filename_must_match_request(self):
        wrong_id = dataclasses.replace(self.frame, qmp_command_id="cmd-99")
        with self.assertRaisesRegex(QmpError, "unmatched QMP id"):
            self._verify(frames=[wrong_id])
        wrong_path = dataclasses.replace(self.frame, path=Path("/other/frame.ppm"))
        with self.assertRaisesRegex(QmpError, "path does not match"):
            self._verify(frames=[wrong_path])

    def test_non_screendump_reply_cannot_authorize_a_frame(self):
        frame = dataclasses.replace(self.frame, qmp_command_id="cmd-1")
        with self.assertRaisesRegex(QmpError, "non-screendump"):
            self._verify(frames=[frame])

    def test_error_reply_cannot_authorize_a_frame(self):
        transcript = [dict(record) for record in self.transcript]
        transcript[2] = {"sequence": 2, "kind": "reply",
                         "message": {"error": {"class": "GenericError"},
                                     "id": "cmd-2"}}
        with self.assertRaisesRegex(QmpError, "returned an error"):
            self._verify(transcript=transcript)

    def test_noncontiguous_request_or_receive_sequence_is_rejected(self):
        requests = {"schema": "qmp-request-ledger/1",
                    "requests": [dict(r) for r in self.requests["requests"]]}
        requests["requests"][1]["sequence"] = 7
        with self.assertRaisesRegex(QmpError, "non-contiguous sequence"):
            self._verify(requests=requests)
        transcript = [dict(record) for record in self.transcript]
        transcript[2]["sequence"] = 7
        with self.assertRaisesRegex(QmpError, "non-contiguous sequence"):
            self._verify(transcript=transcript)

    def test_screendump_arguments_must_be_exact(self):
        for arguments in ({}, {"filename": str(self.path), "extra": True},
                          {"filename": 42}):
            with self.subTest(arguments=arguments):
                requests = {"schema": "qmp-request-ledger/1",
                            "requests": [dict(r) for r in self.requests["requests"]]}
                requests["requests"][1]["arguments"] = arguments
                with self.assertRaisesRegex(QmpError, "invalid arguments"):
                    self._verify(requests=requests)


class _StubClient:
    """Stands in for QmpClient: writes a frame the way QEMU's screendump does."""

    def __init__(self, *, payload: bytes | None = b"P6\n1 1\n255\n\x00\x00\x00",
                 fail: bool = False):
        self.payload = payload
        self.fail = fail
        self.calls: list[str] = []
        self._id = 0

    @property
    def last_command_id(self) -> str:
        return f"cmd-{self._id}"

    def execute(self, command: str, **arguments):
        self._id += 1
        self.calls.append(command)
        if self.fail:
            raise QmpError("screendump refused")
        if self.payload is not None:
            Path(arguments["filename"]).write_bytes(self.payload)
        return {}


class ScreendumpCase(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def _recorder(self, client=None, nonce="nonce1"):
        return ScreendumpRecorder(client or _StubClient(), self.root, nonce,
                                  pid=4242, start_token="tok1")

    def test_capture_binds_process_epoch_step_and_command_id(self):
        recorder = self._recorder()
        dump = recorder.capture("desktop", epoch=1, step="finder-settled")
        record = dump.as_record()
        self.assertEqual(record["pid"], 4242)
        self.assertEqual(record["start_token"], "tok1")
        self.assertEqual(record["epoch"], 1)
        self.assertEqual(record["step"], "finder-settled")
        self.assertEqual(record["seq"], 1)
        self.assertEqual(record["qmp_command_id"], "cmd-1")
        self.assertEqual(len(record["raw_sha256"]), 64)
        self.assertEqual(len(record["normalized_sha256"]), 64)

    def test_sequence_is_monotonic_within_a_nonce(self):
        recorder = self._recorder()
        first = recorder.capture("a", epoch=0, step="s")
        second = recorder.capture("b", epoch=0, step="s")
        self.assertEqual((first.seq, second.seq), (1, 2))
        self.assertNotEqual(first.path, second.path)

    def test_refuses_an_existing_destination(self):
        """A stale artifact or a seq collision would be indistinguishable from
        this capture, so it is refused rather than overwritten."""
        recorder = self._recorder()
        (self.root / "nonce1-001-desktop.ppm").write_bytes(b"stale")
        with self.assertRaises(QmpError) as ctx:
            recorder.capture("desktop", epoch=0, step="s")
        self.assertIn("refusing to overwrite", str(ctx.exception))
        self.assertEqual((self.root / "nonce1-001-desktop.ppm").read_bytes(), b"stale")

    def test_empty_artifact_is_refused_and_removed(self):
        recorder = self._recorder(_StubClient(payload=b""))
        with self.assertRaises(QmpError) as ctx:
            recorder.capture("desktop", epoch=0, step="s")
        self.assertIn("produced no frame", str(ctx.exception))
        self.assertEqual(list(self.root.glob("*.ppm")), [])

    def test_invalid_nonempty_frame_is_refused_and_removed(self):
        """A nonempty but undecodable file is as useless as an empty one, and
        must not be left behind to be mistaken for a frame."""
        recorder = self._recorder(_StubClient(payload=b"not a ppm at all"))
        with self.assertRaises(QmpError) as ctx:
            recorder.capture("desktop", epoch=0, step="s")
        self.assertIn("undecodable", str(ctx.exception))
        self.assertEqual(list(self.root.glob("*.ppm")), [])

    def test_failed_screendump_leaves_no_claimed_file_behind(self):
        recorder = self._recorder(_StubClient(fail=True))
        with self.assertRaises(QmpError):
            recorder.capture("desktop", epoch=0, step="s")
        self.assertEqual(list(self.root.glob("*.ppm")), [])

    def test_unsafe_label_is_rejected(self):
        recorder = self._recorder()
        for bad in ("../escape", "with/slash", "", "a" * 100):
            with self.assertRaises(QmpError):
                recorder.capture(bad, epoch=0, step="s")
        self.assertEqual(list(self.root.glob("*.ppm")), [])

    def test_unsafe_nonce_or_token_is_rejected_at_construction(self):
        with self.assertRaises(QmpError):
            ScreendumpRecorder(_StubClient(), self.root, "../nonce",
                               pid=1, start_token="tok")
        with self.assertRaises(QmpError):
            ScreendumpRecorder(_StubClient(), self.root, "nonce",
                               pid=1, start_token="tok/../x")


class _FakeCompleted:
    def __init__(self, returncode, stdout=""):
        self.returncode = returncode
        self.stdout = stdout
        self.stderr = ""


def fake_runner(returncode, stdout, *, gate_path=None, record=None):
    """Stand in for subprocess.run, optionally writing the gate the CLI expects."""
    def run(argv, **_kwargs):
        if record is not None:
            record.append(list(argv))
        if gate_path is not None:
            Path(gate_path).write_text('{"gate": true}', encoding="utf-8")
        return _FakeCompleted(returncode, stdout)
    return run


class ManifestTreeCase(unittest.TestCase):
    """Provenance is only worth what its immutability is worth."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def test_tree_is_created_exclusively(self):
        campaign = create_campaign_tree(self.root / "c1")
        for name in TREE_DIRS:
            self.assertTrue((campaign / name).is_dir())

    def test_existing_root_is_a_collision_not_a_reuse(self):
        (self.root / "c1").mkdir()
        with self.assertRaises(ProvenanceError) as ctx:
            create_campaign_tree(self.root / "c1")
        self.assertIn("already exists", str(ctx.exception))

    def test_canonical_json_is_byte_stable_across_key_order(self):
        a = canonical_json({"b": 1, "a": [1, 2], "c": {"y": 2, "x": 1}})
        b = canonical_json({"c": {"x": 1, "y": 2}, "a": [1, 2], "b": 1})
        self.assertEqual(a, b)
        self.assertNotIn(b" ", a)          # no incidental whitespace

    def test_publish_is_immutable_and_no_clobber(self):
        target = self.root / "m.json"
        digest = publish_immutable(target, b"payload")
        self.assertEqual(digest, sha256(b"payload").hexdigest())
        self.assertEqual(target.read_bytes(), b"payload")
        with self.assertRaises(ProvenanceError) as ctx:
            publish_immutable(target, b"replacement")
        self.assertIn("refusing to replace", str(ctx.exception))
        self.assertEqual(target.read_bytes(), b"payload")   # untouched

    def test_empty_artifact_is_refused(self):
        with self.assertRaises(ProvenanceError) as ctx:
            publish_immutable(self.root / "empty.json", b"")
        self.assertIn("empty artifact", str(ctx.exception))
        self.assertFalse((self.root / "empty.json").exists())

    def test_short_write_fails_and_leaves_nothing(self):
        """A truncated document must never be published under a full hash."""
        real_write = os.write
        def short(fd, data):
            return real_write(fd, data[:1]) if len(data) > 1 else 0
        os.write = short
        try:
            with self.assertRaises(ProvenanceError):
                publish_immutable(self.root / "m.json", b"a longer payload")
        finally:
            os.write = real_write
        self.assertFalse((self.root / "m.json").exists())
        self.assertEqual(sorted(p.name for p in self.root.glob(".*")), [])

    def test_source_identity_replacement_is_detected_even_with_equal_bytes(self):
        original = self.root / "S.dsk"
        original.write_bytes(b"same-bytes")
        before = file_identity(original)
        original.unlink()
        original.write_bytes(b"same-bytes")        # identical content, new inode
        after = file_identity(original)
        self.assertEqual(before["sha256"], after["sha256"])
        self.assertFalse(same_artifact(before, after))

    def test_file_identity_refuses_a_symlink(self):
        target = self.root / "t.bin"
        target.write_bytes(b"x")
        link = self.root / "l.bin"
        link.symlink_to(target)
        with self.assertRaises(ProvenanceError):
            file_identity(link)

    def test_publish_leaves_no_temp_behind(self):
        publish_immutable(self.root / "m.json", b"x")
        self.assertEqual(sorted(p.name for p in self.root.glob(".*")), [])

    def test_seal_publishes_manifest_and_its_own_hash(self):
        campaign = create_campaign_tree(self.root / "c1")
        record = seal_manifest(campaign, {"a": 1}, name="pre-q2-manifest.json")
        blob = (campaign / "pre-q2-manifest.json").read_bytes()
        self.assertEqual(record["sha256"], sha256(blob).hexdigest())
        side = (campaign / "pre-q2-manifest.json.sha256").read_text()
        self.assertIn(record["sha256"], side)

    def test_a_sealed_manifest_cannot_be_resealed(self):
        campaign = create_campaign_tree(self.root / "c1")
        seal_manifest(campaign, {"a": 1}, name="pre-q2-manifest.json")
        with self.assertRaises(ProvenanceError):
            seal_manifest(campaign, {"a": 2}, name="pre-q2-manifest.json")

    def test_file_identity_binds_stat_and_whole_file_hash(self):
        artifact = self.root / "raw.dsk"
        artifact.write_bytes(b"disk-bytes")
        identity = file_identity(artifact)
        self.assertEqual(identity["sha256"], sha256(b"disk-bytes").hexdigest())
        self.assertEqual(identity["size"], 10)
        self.assertIn(":", identity["ident"])

    def test_file_identity_refuses_a_missing_artifact(self):
        with self.assertRaises(ProvenanceError):
            file_identity(self.root / "absent.dsk")


class AnalyzerContractCase(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = create_campaign_tree(Path(self._tmp.name) / "c1")
        for name in RAW_ENDPOINTS:
            (self.root / "raw" / f"{name}.dsk").write_bytes(name.encode())

    def tearDown(self):
        self._tmp.cleanup()

    def _raw(self, name):
        return self.root / "raw" / f"{name}.dsk"

    def test_exit_codes_match_the_analyzer_vocabulary(self):
        self.assertEqual(ANALYZER_EXITS,
                         {0: "ok", 3: "FAIL", 4: "INCONCLUSIVE", 5: "REJECT",
                          6: "INPUT_ERROR"})

    def test_freeze_requires_exit0_and_frozen_json(self):
        gate = self.root / "gate" / "vm-off-gate.json"
        result = freeze_gate(self.root, self._raw("source"), self._raw("q1a"),
                             self._raw("q1b"),
                             runner=fake_runner(0, '{"verdict": "FROZEN"}',
                                                gate_path=gate))
        self.assertEqual(result.verdict, "FROZEN")
        # stdout and exit are retained verbatim beside the gate.
        self.assertEqual((self.root / "gate" / "freeze.stdout.json").read_text(),
                         '{"verdict": "FROZEN"}')
        self.assertEqual((self.root / "gate" / "freeze.exit").read_text().strip(), "0")

    def test_freeze_rejecting_is_inconclusive_not_a_pass(self):
        with self.assertRaises(CampaignError) as ctx:
            freeze_gate(self.root, self._raw("source"), self._raw("q1a"),
                        self._raw("q1b"),
                        runner=fake_runner(5, '{"verdict": "REJECT"}'))
        self.assertEqual(ctx.exception.code, Exit.INCONCLUSIVE)
        self.assertIn("REJECT", ctx.exception.reason)

    def test_exit_zero_without_frozen_verdict_is_refused(self):
        """Exit code alone is never the authority."""
        gate = self.root / "gate" / "vm-off-gate.json"
        with self.assertRaises(CampaignError) as ctx:
            freeze_gate(self.root, self._raw("source"), self._raw("q1a"),
                        self._raw("q1b"),
                        runner=fake_runner(0, '{"verdict": "PASS"}', gate_path=gate))
        self.assertEqual(ctx.exception.code, Exit.INCONCLUSIVE)

    def test_frozen_verdict_without_a_written_gate_is_a_provenance_error(self):
        with self.assertRaises(ProvenanceError):
            freeze_gate(self.root, self._raw("source"), self._raw("q1a"),
                        self._raw("q1b"),
                        runner=fake_runner(0, '{"verdict": "FROZEN"}'))

    def test_signal_death_is_inconclusive(self):
        with self.assertRaises(CampaignError) as ctx:
            run_analyzer(["x"], "check", runner=fake_runner(-9, ""))
        self.assertEqual(ctx.exception.code, Exit.INCONCLUSIVE)
        self.assertIn("signal 9", ctx.exception.reason)

    def test_undocumented_exit_is_inconclusive(self):
        with self.assertRaises(CampaignError) as ctx:
            run_analyzer(["x"], "check", runner=fake_runner(2, '{"verdict": "PASS"}'))
        self.assertEqual(ctx.exception.code, Exit.INCONCLUSIVE)
        self.assertIn("outside its documented set", ctx.exception.reason)

    def test_unparseable_stdout_is_inconclusive(self):
        with self.assertRaises(CampaignError) as ctx:
            run_analyzer(["x"], "check", runner=fake_runner(0, "not json"))
        self.assertEqual(ctx.exception.code, Exit.INCONCLUSIVE)
        self.assertIn("not JSON", ctx.exception.reason)

    def test_every_exit_verdict_mismatch_is_inconclusive(self):
        """Reading either signal alone would let a disagreement pass."""
        mismatches = [(0, '{"verdict": "FAIL"}'), (3, '{"verdict": "PASS"}'),
                      (4, '{"verdict": "FAIL"}'), (5, '{"verdict": "INCONCLUSIVE"}'),
                      (6, '{"verdict": "REJECT"}'), (0, '{"verdict": "FROZEN"}')]
        for code, body in mismatches:
            with self.assertRaises(CampaignError) as ctx:
                run_analyzer(["x"], "check", runner=fake_runner(code, body))
            self.assertEqual(ctx.exception.code, Exit.INCONCLUSIVE)
            self.assertIn("not the documented", ctx.exception.reason)

    def test_every_documented_pair_is_accepted(self):
        for code, verdict in list(ANALYZER_PAIRS.items()) + [(0, "PASS")]:
            result = run_analyzer(["x"], "check",
                                  runner=fake_runner(code, json.dumps({"verdict": verdict})))
            self.assertEqual(result.verdict, verdict)

    def test_non_object_json_is_inconclusive(self):
        for body in ("[1, 2]", '"PASS"', "42", "null"):
            with self.assertRaises(CampaignError) as ctx:
                run_analyzer(["x"], "check", runner=fake_runner(0, body))
            self.assertEqual(ctx.exception.code, Exit.INCONCLUSIVE)
            self.assertIn("not a JSON object", ctx.exception.reason)

    def test_freeze_exit_zero_must_carry_frozen_not_pass(self):
        with self.assertRaises(CampaignError) as ctx:
            run_analyzer(["x"], "freeze", runner=fake_runner(0, '{"verdict": "PASS"}'))
        self.assertIn("'FROZEN'", ctx.exception.reason)

    def test_check_records_stdout_and_exit_verbatim_for_a_non_pass(self):
        result = check_gate(self.root, self._raw("source"), self._raw("q1a"),
                            self._raw("q1b"), self._raw("q2"),
                            runner=fake_runner(3, '{"verdict": "FAIL"}'))
        self.assertEqual(result.verdict, "FAIL")
        self.assertEqual(result.exit_code, 3)
        self.assertEqual((self.root / "check" / "check.stdout.json").read_text(),
                         '{"verdict": "FAIL"}')
        self.assertEqual((self.root / "check" / "check.exit").read_text().strip(), "3")

    def test_freeze_argv_excludes_q2(self):
        """The freeze grammar must not see the treatment."""
        gate = self.root / "gate" / "vm-off-gate.json"
        seen = []
        freeze_gate(self.root, self._raw("source"), self._raw("q1a"),
                    self._raw("q1b"),
                    runner=fake_runner(0, '{"verdict": "FROZEN"}',
                                       gate_path=gate, record=seen))
        argv = seen[0]
        self.assertIn("freeze", argv)
        self.assertNotIn(str(self._raw("q2")), argv)


class ProcessIdentityCase(unittest.TestCase):
    """A PID is not an identity. The token is, and the verifier derives it."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        self.run_dir = self.root / "run"
        self.run_dir.mkdir()
        (self.run_dir / "qemu.pid").write_text("4242\n", encoding="utf-8")
        self._socks = []
        self._bind(self.run_dir / "qmp.sock")
        self._bind(self.run_dir / "mon.sock")
        self.binary = self.root / "qemu-system-ppc"
        self.binary.write_bytes(b"qemu")
        stat = self.binary.stat()
        self.expected = {"path": str(self.binary),
                         "ident": f"{stat.st_dev}:{stat.st_ino}",
                         "sha256": sha256(b"qemu").hexdigest()}

    def _bind(self, path):
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.bind(str(path))
        self._socks.append(sock)
        return sock

    def tearDown(self):
        for sock in self._socks:
            sock.close()
        self._tmp.cleanup()

    def _ps(self, *, lstart="Fri Aug 29 21:00:00 2026", command=None, rows=1,
            returncode=0):
        command = command if command is not None else str(self.binary)

        def runner(argv, **_kwargs):
            field = argv[2]
            value = lstart if field == "lstart=" else command
            body = "\n".join([value] * rows)
            return _FakeCompleted(returncode, body + ("\n" if body else ""))
        return runner

    def _sample(self, **kwargs):
        return sample_process_identity(
            self.run_dir, self.expected, "nonce1",
            platform=kwargs.pop("platform", "darwin"),
            runner=kwargs.pop("runner", self._ps()), **kwargs)

    @staticmethod
    def _gone_probe(_pid, _signal):
        raise ProcessLookupError("no such process")

    @staticmethod
    def _alive_probe(_pid, _signal):
        return None

    @staticmethod
    def _denied_probe(_pid, _signal):
        raise PermissionError("operation not permitted")

    def test_token_is_stable_across_repeated_sampling(self):
        first, second = self._sample(), self._sample()
        self.assertEqual(first.start_token, second.start_token)
        self.assertEqual(len(first.start_token), 64)
        require_stable_identity(first, second, moment="around QMP negotiation")

    def test_same_pid_with_a_new_start_time_is_a_different_process(self):
        """PID reuse's exact shape: the number survives, the process does not."""
        first = self._sample()
        second = self._sample(runner=self._ps(lstart="Fri Aug 29 22:30:00 2026"))
        self.assertEqual(first.pid, second.pid)
        self.assertNotEqual(first.start_token, second.start_token)
        with self.assertRaises(IdentityError) as ctx:
            require_stable_identity(first, second, moment="across Restart")
        self.assertIn("start token changed", ctx.exception.args[0])

    def test_changed_pid_is_rejected(self):
        first = self._sample()
        (self.run_dir / "qemu.pid").write_text("99\n", encoding="utf-8")
        second = self._sample()
        with self.assertRaises(IdentityError) as ctx:
            require_stable_identity(first, second, moment="across Restart")
        self.assertIn("pid changed", ctx.exception.args[0])

    def test_socket_inode_swap_changes_the_token(self):
        """A replaced socket means a different channel, not the same run."""
        first = self._sample()
        (self.run_dir / "qmp.sock").unlink()
        self._bind(self.run_dir / "qmp.sock")
        second = self._sample()
        self.assertNotEqual(first.start_token, second.start_token)

    def test_a_regular_file_is_not_a_socket(self):
        (self.run_dir / "qmp.sock").unlink()
        (self.run_dir / "qmp.sock").write_bytes(b"not a socket")
        with self.assertRaises(IdentityError) as ctx:
            self._sample()
        self.assertIn("not a socket", ctx.exception.args[0])

    def test_a_symlinked_socket_is_refused(self):
        real = self.root / "elsewhere.sock"
        self._bind(real)
        (self.run_dir / "qmp.sock").unlink()
        (self.run_dir / "qmp.sock").symlink_to(real)
        with self.assertRaises(IdentityError) as ctx:
            self._sample()
        self.assertIn("symlink", ctx.exception.args[0])

    def test_binary_replacement_is_detected(self):
        """The observed binary is measured, never copied from the expectation."""
        self.binary.write_bytes(b"different-qemu")
        with self.assertRaises(IdentityError) as ctx:
            self._sample()
        self.assertIn("was replaced", ctx.exception.args[0])

    def test_observed_binary_hash_is_measured_not_asserted(self):
        identity = self._sample()
        self.assertEqual(identity.facts["binary"]["sha256"],
                         sha256(b"qemu").hexdigest())

    def test_command_not_resolving_to_the_preregistered_binary_is_refused(self):
        other = self.root / "other-binary"
        other.write_bytes(b"x")
        with self.assertRaises(IdentityError) as ctx:
            self._sample(runner=self._ps(command=str(other)))
        self.assertIn("is not the preregistered", ctx.exception.args[0])

    def test_ambiguous_ps_rows_are_inconclusive(self):
        with self.assertRaises(IdentityError) as ctx:
            self._sample(runner=self._ps(rows=2))
        self.assertIn("identity is ambiguous", ctx.exception.args[0])

    def test_process_disappearing_during_sampling_is_inconclusive(self):
        with self.assertRaises(IdentityObservationError) as ctx:
            self._sample(runner=self._ps(returncode=1),
                         process_probe=self._alive_probe)
        self.assertIn("still exists", ctx.exception.args[0])

    def test_kernel_esrch_has_distinct_no_such_process_taxonomy(self):
        with self.assertRaises(NoSuchProcess):
            self._sample(runner=self._ps(returncode=1),
                         process_probe=self._gone_probe)

    def test_missing_socket_is_inconclusive(self):
        (self.run_dir / "qmp.sock").unlink()
        with self.assertRaises(IdentityError) as ctx:
            self._sample()
        self.assertIn("socket is missing", ctx.exception.args[0])

    def test_unsupported_platform_is_inconclusive(self):
        with self.assertRaises(IdentityError) as ctx:
            self._sample(platform="win32")
        self.assertIn("unsupported platform", ctx.exception.args[0])

    def test_malformed_pid_file_is_a_provenance_error(self):
        for bad in ("", "not-a-pid\n", "0\n", "-1\n", "1 2\n"):
            (self.run_dir / "qemu.pid").write_text(bad, encoding="utf-8")
            with self.assertRaises(ProvenanceError):
                self._sample()

    def test_linux_facts_are_read_from_proc(self):
        proc = self.root / "proc" / "4242"
        proc.mkdir(parents=True)
        (proc / "stat").write_text(
            "4242 (qemu-system-ppc) S " + " ".join(str(i) for i in range(4, 23)),
            encoding="utf-8")
        link = proc / "exe"
        link.symlink_to(self.binary)
        identity = sample_process_identity(
            self.run_dir, self.expected, "nonce1", platform="linux",
            proc_root=self.root / "proc")
        self.assertEqual(identity.facts["os"]["kind"], "linux-proc")
        self.assertEqual(len(identity.start_token), 64)

    def test_greeting_is_not_part_of_the_start_token(self):
        """Another process could speak QMP; the greeting is transcript evidence
        about the channel, never authority about which process answers."""
        identity = self._sample()
        self.assertNotIn("greeting", canonical_json(identity.facts).decode())
        self.assertNotIn("QMP", canonical_json(identity.facts).decode())

    def test_shutdown_requires_the_exact_process_to_be_gone(self):
        identity = self._sample()
        with self.assertRaises(IdentityError) as ctx:
            require_process_gone(identity, self.run_dir, platform="darwin",
                                 runner=self._ps())
        self.assertIn("did not exit", ctx.exception.args[0])

    def test_a_reused_pid_with_different_start_facts_counts_as_gone(self):
        """kill -0 would say the process is alive; the start facts say otherwise."""
        identity = self._sample()
        result = require_process_gone(
            identity, self.run_dir, platform="darwin",
            runner=self._ps(lstart="Sat Aug 30 09:00:00 2026"))
        self.assertTrue(result["gone"])
        self.assertIn("reused", result["how"])

    def test_vanished_process_counts_as_gone(self):
        identity = self._sample()
        result = require_process_gone(identity, self.run_dir, platform="darwin",
                                      runner=self._ps(returncode=1),
                                      process_probe=self._gone_probe)
        self.assertTrue(result["gone"])

    def test_ps_failure_while_pid_exists_never_counts_as_gone(self):
        identity = self._sample()
        with self.assertRaises(IdentityObservationError) as ctx:
            require_process_gone(
                identity, self.run_dir, platform="darwin",
                runner=self._ps(returncode=2), process_probe=self._alive_probe)
        self.assertIn("still exists", str(ctx.exception))

    def test_permission_denied_probe_never_counts_as_gone(self):
        identity = self._sample()
        with self.assertRaises(IdentityObservationError) as ctx:
            require_process_gone(
                identity, self.run_dir, platform="darwin",
                runner=self._ps(returncode=1), process_probe=self._denied_probe)
        self.assertIn("cannot determine whether", str(ctx.exception))

    def test_unsupported_platform_never_counts_as_gone(self):
        identity = self._sample()
        with self.assertRaises(IdentityObservationError) as ctx:
            require_process_gone(identity, self.run_dir, platform="win32")
        self.assertIn("unsupported platform", str(ctx.exception))

    def test_missing_linux_proc_with_live_pid_never_counts_as_gone(self):
        identity = self._sample()
        with self.assertRaises(IdentityObservationError) as ctx:
            require_process_gone(
                identity, self.run_dir, platform="linux",
                proc_root=self.root / "missing-proc",
                process_probe=self._alive_probe)
        self.assertIn("still exists", str(ctx.exception))

    def test_missing_linux_proc_and_esrch_proves_gone(self):
        identity = self._sample()
        result = require_process_gone(
            identity, self.run_dir, platform="linux",
            proc_root=self.root / "missing-proc",
            process_probe=self._gone_probe)
        self.assertTrue(result["gone"])
        self.assertIn("no longer resolves", result["how"])

    def test_socket_loss_never_proves_the_process_is_gone(self):
        """Absence of a socket says nothing about whether QEMU exited."""
        identity = self._sample()
        (self.run_dir / "qmp.sock").unlink()
        with self.assertRaises(IdentityError) as ctx:
            require_process_gone(identity, self.run_dir, platform="darwin",
                                 runner=self._ps())
        self.assertIn("did not exit", ctx.exception.args[0])

    def test_pid_corruption_at_shutdown_is_a_provenance_error(self):
        identity = self._sample()
        (self.run_dir / "qemu.pid").write_text("garbage\n", encoding="utf-8")
        with self.assertRaises(ProvenanceError):
            require_process_gone(identity, self.run_dir, platform="darwin",
                                 runner=self._ps())

    def test_pid_file_changing_at_shutdown_is_a_provenance_error(self):
        identity = self._sample()
        (self.run_dir / "qemu.pid").write_text("777\n", encoding="utf-8")
        with self.assertRaises(ProvenanceError) as ctx:
            require_process_gone(identity, self.run_dir, platform="darwin",
                                 runner=self._ps())
        self.assertIn("qemu.pid changed", str(ctx.exception))


class _FakeDriver:
    """A two-phase driver returning only raw artifacts, never conclusions.

    It behaves like a real guest in the way that matters most here: after the
    run it has WRITTEN to its clone, so the clone is no longer byte-identical to
    the source. A fixture that never mutated the clone is what let a wrong
    "clone must equal source" check survive review.
    """

    def __init__(self, case, *, clean_for=None, epochs_for=None,
                 mutate_source=None, steps_for=None, tamper=None,
                 skip_mutation=False):
        self.case = case
        self.clean_for = clean_for or {}
        self.epochs_for = epochs_for or {}
        self.mutate_source = mutate_source
        self.steps_for = steps_for or {}
        self.tamper = tamper
        self.skip_mutation = skip_mutation
        self.run_dirs = {}

    # -- phase 1: derive -------------------------------------------------
    def derive(self, arm, context):
        clone = context["root"] / "raw" / f"{arm.value}.dsk"
        clone.write_bytes(context["source"].read_bytes())   # faithful cp -c
        run_dir = context["root"] / "runs" / arm.value
        run_dir.mkdir(parents=True)
        self.run_dirs[arm] = run_dir
        (run_dir / "qemu.pid").write_text("4242\n", encoding="utf-8")
        self.case.bind_socket(run_dir / "qmp.sock")
        self.case.bind_socket(run_dir / "mon.sock")
        (run_dir / "derive-record.txt").write_text(
            "schema=qemu-rig-derive/1\n"
            f"source_path={context['source']}\n"
            f"source_sha256={sha256(context['source'].read_bytes()).hexdigest()}\n"
            f"clone_path={clone}\n"
            "clone_method=cp-c\n"
            f"clone_sha256={sha256(clone.read_bytes()).hexdigest()}\n"
            "clone_snapshot=off\n", encoding="utf-8")
        return clone

    # -- phase 2: run ----------------------------------------------------
    def run(self, arm, context):
        run_dir = self.run_dirs[arm]
        clone = context["root"] / "raw" / f"{arm.value}.dsk"
        if not self.skip_mutation:
            # A guest that boots and shuts down writes to its disk.
            with open(clone, "r+b") as handle:
                handle.seek(0, 2)
                handle.write(b"guest-writes-" + arm.value.encode())
        if self.mutate_source == arm:
            context["source"].write_bytes(b"tampered-medium")

        identity = self.case.identity(run_dir)
        steps = self.steps_for.get(arm, canonical_steps(arm))
        epochs = self.epochs_for.get(arm, EXPECTED_EPOCHS[arm])
        raw_messages = [
            ("greeting", {"QMP": {"version": {}}}),
            ("reply", {"return": {}, "id": "cmd-1"}),
        ]

        state_steps = [(e, st) for e, st in canonical_steps(arm)
                       if st in (Step.MEMORY_ON, Step.MEMORY_OFF)]
        frames, visuals = [], []
        for index, (epoch, step) in enumerate(state_steps, start=1):
            frame = self.case.frame(run_dir, nonce=context["nonce"], seq=index,
                                    epoch=epoch, step=step.value,
                                    token=identity.start_token)
            frames.append(frame)
            visuals.append(self.case.visual(
                frame, "on" if step is Step.MEMORY_ON else "off"))
            raw_messages.append(("reply", {"return": {},
                                            "id": f"cmd-{index + 1}"}))
        if epochs > 1:
            raw_messages.append((
                "event", {"event": "RESET", "data": {"guest": True},
                          "timestamp": {"seconds": 1, "microseconds": 0}}))
        raw_messages.append((
            "event", {"event": "SHUTDOWN", "data": {"guest": True},
                      "timestamp": {"seconds": 2, "microseconds": 0}}))
        messages = tuple({"sequence": seq, "kind": kind, "message": message}
                         for seq, (kind, message) in enumerate(raw_messages))

        result = ArmRunResult(
            run_dir=run_dir,
            rig_argv=(str(self.case.rig), "--qmp", f"--rundir={run_dir}"),
            rig_env={"QEMU_DISK_DERIVE": str(context["source"])},
            qmp_messages=messages,
            frames=tuple(frames),
            identities=tuple((name, identity)
                             for name in IDENTITY_BOUNDARIES[arm]),
            visuals=tuple(visuals),
            exit_info={"code": 0},
            clean=self.clean_for.get(arm, True),
            cleanup_note=("SIGKILL" if self.clean_for.get(arm) is False else ""))
        return self.tamper(result, arm) if self.tamper else result


class FullSequenceCase(unittest.TestCase):
    """The ordering, the seal timing and the manifest binding, end to end."""

    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)
        self.source = self.root / "S.dsk"
        self.source.write_bytes(b"source-medium" * 64)
        self.campaign = self.root / "campaign"
        self.rig = self.root / "qemu_oracle/qemu-rig.sh"
        self.rig.parent.mkdir(parents=True, exist_ok=True)
        self.rig.write_text("#!/bin/bash\n", encoding="utf-8")
        self._socks = []
        self.seen_freeze_before_q2 = []

    def tearDown(self):
        for sock in self._socks:
            sock.close()
        self._tmp.cleanup()

    # -- fixture helpers --------------------------------------------------

    def bind_socket(self, path):
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.bind(str(path))
        self._socks.append(sock)
        return sock

    def identity(self, run_dir):
        binary = self.root / "qemu-system-ppc"
        if not binary.exists():
            binary.write_bytes(b"qemu")
        stat = binary.stat()
        expected = {"path": str(binary), "ident": f"{stat.st_dev}:{stat.st_ino}",
                    "sha256": sha256(b"qemu").hexdigest()}

        def ps(argv, **_kwargs):
            value = ("Fri Aug 29 21:00:00 2026" if argv[2] == "lstart="
                     else str(binary))
            return _FakeCompleted(0, value + "\n")

        return sample_process_identity(run_dir, expected, "n1",
                                       platform="darwin", runner=ps)

    def frame(self, run_dir, *, nonce, seq, epoch, step, token):
        from sse2e.qemu_ui import Screendump
        path = run_dir / f"{nonce}-{seq:03d}-{step}.ppm"
        path.write_bytes(b"P6\n1 1\n255\n" + bytes([seq, seq, seq]))
        blob = path.read_bytes()
        return Screendump(path=path, nonce=nonce, seq=seq,
                          raw_sha256=sha256(blob).hexdigest(),
                          normalized_sha256=sha256(blob + b"norm").hexdigest(),
                          pid=4242, start_token=token, epoch=epoch, step=step,
                          qmp_command_id=f"cmd-{seq + 1}")

    def visual(self, frame, state):
        from sse2e.classic_ui_visual import VmStateEvidence
        return VmStateEvidence(
            state=state, frame_nonce=frame.nonce, frame_seq=frame.seq,
            frame_normalized_sha256=frame.normalized_sha256,
            region=(0, 0, 10, 10), reason="fixture")

    def _config(self):
        return {"campaign_root": self.campaign, "source": self.source,
                "nonce": "n1", "qemu_rig": str(self.rig),
                "qemu_binary": {"path": "/usr/bin/qemu", "ident": "1:2",
                                "sha256": "0" * 64}}

    def _driver(self, **kwargs):
        return _FakeDriver(self, **kwargs)

    def _analyzer(self, freeze_out='{"verdict": "FROZEN"}',
                  check_out='{"verdict": "PASS"}', freeze_exit=0, check_exit=0):
        def runner(argv, **_kwargs):
            if "freeze" in argv:
                gate = argv[argv.index("--out") + 1]
                self.seen_freeze_before_q2.append(
                    not (self.campaign / "raw" / "q2.dsk").exists())
                Path(gate).write_text('{"gate": true}', encoding="utf-8")
                return _FakeCompleted(freeze_exit, freeze_out)
            return _FakeCompleted(check_exit, check_out)
        return runner

    # -- positives --------------------------------------------------------

    def test_positive_full_sequence_with_written_clones(self):
        """Every arm's clone is MUTATED by its guest, as a real run would be."""
        result = execute_campaign(self._config(), self._driver(),
                                  analyzer_runner=self._analyzer())
        self.assertEqual(result["campaign_verdict"], "PASS")
        self.assertEqual(result["sequence_verdict"], "PASS")
        self.assertEqual(result["analyzer_verdict"], "PASS")
        self.assertEqual(self.seen_freeze_before_q2, [True])
        final = json.loads((self.campaign / "campaign-manifest.json").read_text())
        for arm in final["arms"]:
            before = arm["clone"]["before"]
            after = arm["clone"]["after"]
            # The guest wrote: the clone is no longer the source, and that is
            # exactly what a real arm must be allowed to produce.
            self.assertNotEqual(before["sha256"], after["sha256"])
            self.assertGreater(after["size"], before["size"])
            self.assertEqual(before["ident"], after["ident"])
            self.assertEqual(before["sha256"],
                             sha256(b"source-medium" * 64).hexdigest())

    def test_manifest_binds_typed_evidence(self):
        execute_campaign(self._config(), self._driver(),
                         analyzer_runner=self._analyzer())
        final = json.loads((self.campaign / "campaign-manifest.json").read_text())
        arms = {a["arm"]: a for a in final["arms"]}
        q2 = arms["q2"]
        self.assertEqual([i["boundary"] for i in q2["identities"]],
                         list(IDENTITY_BOUNDARIES[Arm.Q2]))
        self.assertEqual(len(q2["identities"][0]["start_token"]), 64)
        self.assertIn("--qmp", q2["rig"]["argv"])
        self.assertEqual(q2["rig"]["env"]["QEMU_DISK_DERIVE"], str(self.source))
        self.assertEqual(q2["derive_record"]["fields"]["clone_snapshot"], "off")
        self.assertEqual(q2["epochs"], 2)
        # Q2 asserts Memory state three times: On then Off in epoch 0, and Off
        # again in the freshly booted epoch 1.
        self.assertEqual(len(q2["visuals"]), 3)
        self.assertEqual([v["state"] for v in q2["visuals"]], ["on", "off", "off"])
        self.assertEqual(final["analyzer_verdict"], "PASS")
        self.assertIn("before_freeze", final["analyzer_tool"])

    # -- forged, well-shaped negatives ------------------------------------

    def test_a_clone_not_derived_from_the_source_is_refused(self):
        class Forged(_FakeDriver):
            def derive(self, arm, context):
                clone = super().derive(arm, context)
                clone.write_bytes(b"not-the-source")   # before clone_before
                return clone
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), Forged(self),
                             analyzer_runner=self._analyzer())
        self.assertIn("faithful copy of the source at derive time", str(ctx.exception))

    def test_a_replaced_clone_during_the_run_is_refused(self):
        class Swapper(_FakeDriver):
            def run(self, arm, context):
                result = super().run(arm, context)
                clone = context["root"] / "raw" / f"{arm.value}.dsk"
                data = clone.read_bytes()
                clone.unlink()
                clone.write_bytes(data)                # new inode
                return result
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), Swapper(self),
                             analyzer_runner=self._analyzer())
        self.assertIn("replaced during the run", str(ctx.exception))

    def test_a_shrunken_clone_is_refused(self):
        class Shrinker(_FakeDriver):
            def run(self, arm, context):
                result = super().run(arm, context)
                clone = context["root"] / "raw" / f"{arm.value}.dsk"
                with open(clone, "r+b") as handle:
                    handle.truncate(8)
                return result
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), Shrinker(self),
                             analyzer_runner=self._analyzer())
        self.assertIn("shrank during the run", str(ctx.exception))

    def test_a_derive_record_disagreeing_with_the_clone_is_refused(self):
        class Liar(_FakeDriver):
            def derive(self, arm, context):
                clone = super().derive(arm, context)
                record = self.run_dirs[arm] / "derive-record.txt"
                record.write_text(
                    record.read_text().replace(
                        f"clone_sha256={sha256(clone.read_bytes()).hexdigest()}",
                        "clone_sha256=" + "0" * 64), encoding="utf-8")
                return clone
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), Liar(self),
                             analyzer_runner=self._analyzer())
        self.assertIn("disagrees with the clone", str(ctx.exception))

    def test_a_derive_record_using_snapshot_mode_is_refused(self):
        class Snapshotter(_FakeDriver):
            def derive(self, arm, context):
                clone = super().derive(arm, context)
                record = self.run_dirs[arm] / "derive-record.txt"
                record.write_text(
                    record.read_text().replace(
                        "clone_snapshot=off", "clone_snapshot=on"),
                    encoding="utf-8")
                return clone
        with self.assertRaisesRegex(
                ProvenanceError, r"q1a derive record is not snapshot=off"):
            execute_campaign(self._config(), Snapshotter(self),
                             analyzer_runner=self._analyzer())

    def test_a_derive_record_without_cp_c_is_refused(self):
        class Copier(_FakeDriver):
            def derive(self, arm, context):
                clone = super().derive(arm, context)
                record = self.run_dirs[arm] / "derive-record.txt"
                record.write_text(
                    record.read_text().replace(
                        "clone_method=cp-c", "clone_method=cp"),
                    encoding="utf-8")
                return clone
        with self.assertRaisesRegex(
                ProvenanceError, r"q1a derive record is not a cp-c clone"):
            execute_campaign(self._config(), Copier(self),
                             analyzer_runner=self._analyzer())

    def test_argv_without_derive_env_is_refused(self):
        def tamper(result, arm):
            return dataclasses.replace(result, rig_env={})
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())
        self.assertIn("did not derive from the campaign source", str(ctx.exception))

    def test_argv_without_qmp_is_refused(self):
        def tamper(result, arm):
            return dataclasses.replace(
                result, rig_argv=(str(self.rig), f"--rundir={result.run_dir}"))
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())
        self.assertIn("does not enable QMP", str(ctx.exception))

    def test_a_visual_pointing_at_another_frame_is_refused(self):
        def tamper(result, arm):
            if not result.visuals:
                return result
            first = result.visuals[0]
            forged = dataclasses.replace(first, frame_seq=99)
            return dataclasses.replace(result, visuals=(forged,) + result.visuals[1:])
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())
        self.assertIn("which this arm did not capture", str(ctx.exception))

    def test_a_visual_with_a_wrong_hash_is_refused(self):
        def tamper(result, arm):
            first = result.visuals[0]
            forged = dataclasses.replace(first, frame_normalized_sha256="0" * 64)
            return dataclasses.replace(result, visuals=(forged,) + result.visuals[1:])
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())
        self.assertIn("does not match frame", str(ctx.exception))

    def test_missing_identity_boundaries_are_refused(self):
        def tamper(result, arm):
            return dataclasses.replace(result, identities=result.identities[:1])
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())
        self.assertIn("not the required", str(ctx.exception))

    def test_a_host_reset_is_refused(self):
        def tamper(result, arm):
            messages = tuple(
                dict(m, message=dict(m["message"], data={"guest": False}))
                if m["kind"] == "event" and m["message"]["event"] == "RESET"
                else m for m in result.qmp_messages)
            return dataclasses.replace(result, qmp_messages=messages)
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())
        self.assertIn("inadmissible", str(ctx.exception))

    def test_duplicate_qmp_reply_ids_are_refused(self):
        def tamper(result, arm):
            messages = tuple(
                dict(m, message=dict(m["message"], id="cmd-1"))
                if m["kind"] == "reply" else m for m in result.qmp_messages)
            return dataclasses.replace(result, qmp_messages=messages)
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())
        self.assertIn("duplicated", str(ctx.exception))

    def test_a_non_event_qmp_record_is_refused(self):
        def tamper(result, arm):
            messages = list(result.qmp_messages)
            event_index = next(i for i, item in enumerate(messages)
                               if item["kind"] == "event")
            raw = dict(messages[event_index]["message"])
            raw.pop("event")
            messages[event_index] = dict(messages[event_index], message=raw)
            return dataclasses.replace(result, qmp_messages=messages)
        with self.assertRaisesRegex(
                ProvenanceError, r"QMP transcript record .* has unknown shape"):
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())

    def test_qmp_receive_sequence_gap_is_refused_exactly(self):
        def tamper(result, arm):
            messages = list(result.qmp_messages)
            messages[1] = dict(messages[1], sequence=99)
            return dataclasses.replace(result, qmp_messages=tuple(messages))
        with self.assertRaisesRegex(
                ProvenanceError,
                r"QMP transcript record 1 has non-contiguous receive sequence"):
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())

    def test_qmp_lifecycle_event_without_guest_attribution_is_refused_exactly(self):
        def tamper(result, arm):
            messages = list(result.qmp_messages)
            index = next(i for i, item in enumerate(messages)
                         if item["kind"] == "event")
            raw = dict(messages[index]["message"])
            raw["data"] = {}
            messages[index] = dict(messages[index], message=raw)
            return dataclasses.replace(result, qmp_messages=tuple(messages))
        with self.assertRaisesRegex(
                ProvenanceError,
                r"QMP (RESET|SHUTDOWN) event record .* lacks exact guest attribution"):
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())

    def test_qmp_event_without_exact_timestamp_is_refused_exactly(self):
        def tamper(result, arm):
            messages = list(result.qmp_messages)
            index = next(i for i, item in enumerate(messages)
                         if item["kind"] == "event")
            raw = dict(messages[index]["message"])
            raw["timestamp"] = {"seconds": 1}
            messages[index] = dict(messages[index], message=raw)
            return dataclasses.replace(result, qmp_messages=tuple(messages))
        with self.assertRaisesRegex(
                ProvenanceError, r"QMP event record .* has no exact timestamp"):
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())

    def test_qmp_event_timestamp_regression_is_refused_exactly(self):
        def tamper(result, arm):
            if arm is not Arm.Q2:
                return result
            messages = list(result.qmp_messages)
            index = max(i for i, item in enumerate(messages)
                        if item["kind"] == "event")
            raw = dict(messages[index]["message"])
            raw["timestamp"] = {"seconds": 0, "microseconds": 0}
            messages[index] = dict(messages[index], message=raw)
            return dataclasses.replace(result, qmp_messages=tuple(messages))
        with self.assertRaisesRegex(
                ProvenanceError, r"QMP event timestamps move backwards"):
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())

    def test_unsolicited_qmp_reply_is_refused_exactly(self):
        def tamper(result, arm):
            messages = list(result.qmp_messages)
            index = next(i for i, item in enumerate(messages)
                         if item["kind"] == "reply")
            raw = dict(messages[index]["message"], id="cmd-99")
            messages[index] = dict(messages[index], message=raw)
            return dataclasses.replace(result, qmp_messages=tuple(messages))
        with self.assertRaisesRegex(
                ProvenanceError,
                r"QMP reply record 1 is unsolicited or out of order"):
            execute_campaign(self._config(), self._driver(tamper=tamper),
                             analyzer_runner=self._analyzer())

    def test_forced_cleanup_invalidates_the_campaign(self):
        with self.assertRaises(CampaignError) as ctx:
            execute_campaign(self._config(),
                             self._driver(clean_for={Arm.Q1B: False}),
                             analyzer_runner=self._analyzer())
        self.assertEqual(ctx.exception.code, Exit.INCONCLUSIVE)
        self.assertIn("not admissible", ctx.exception.reason)
        self.assertFalse((self.campaign / "pre-q2-manifest.json").exists())

    def test_source_mutation_during_a_control_is_a_provenance_error(self):
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(),
                             self._driver(mutate_source=Arm.Q1A),
                             analyzer_runner=self._analyzer())
        self.assertIn("source identity changed", str(ctx.exception))

    def test_a_non_frozen_freeze_stops_before_q2(self):
        with self.assertRaises(CampaignError) as ctx:
            execute_campaign(self._config(), self._driver(),
                             analyzer_runner=self._analyzer(
                                 freeze_out='{"verdict": "REJECT"}', freeze_exit=5))
        self.assertEqual(ctx.exception.code, Exit.INCONCLUSIVE)
        self.assertFalse((self.campaign / "raw" / "q2.dsk").exists())

    def test_a_failing_check_governs_the_aggregate(self):
        result = execute_campaign(self._config(), self._driver(),
                                  analyzer_runner=self._analyzer(
                                      check_out='{"verdict": "FAIL"}', check_exit=3))
        self.assertEqual(result["sequence_verdict"], "PASS")
        self.assertEqual(result["analyzer_verdict"], "FAIL")
        self.assertEqual(result["campaign_verdict"], "FAIL")

    def test_gate_mutation_between_seal_and_check_is_detected(self):
        def analyzer(argv, **_kwargs):
            if "freeze" in argv:
                Path(argv[argv.index("--out") + 1]).write_text(
                    '{"gate": true}', encoding="utf-8")
                return _FakeCompleted(0, '{"verdict": "FROZEN"}')
            (self.campaign / "gate" / "vm-off-gate.json").write_text(
                '{"gate": "tampered"}', encoding="utf-8")
            return _FakeCompleted(0, '{"verdict": "PASS"}')
        with self.assertRaises(ProvenanceError) as ctx:
            execute_campaign(self._config(), self._driver(),
                             analyzer_runner=analyzer)
        self.assertIn("gate changed", str(ctx.exception))

    def test_an_existing_campaign_root_is_refused(self):
        self.campaign.mkdir()
        with self.assertRaises(ProvenanceError):
            execute_campaign(self._config(), self._driver(),
                             analyzer_runner=self._analyzer())


class InstallerBlockstatsCase(unittest.TestCase):
    @staticmethod
    def _rows(cd=(100, 0, 4, 0), target=(20, 30, 2, 3)):
        names = ("rd_bytes", "wr_bytes", "rd_operations", "wr_operations")
        return [
            {"device": "installer-cd-drive", "node-name": "installer-cd",
             "stats": dict(zip(names, cd))},
            {"device": "install-target-drive", "node-name": "install-target",
             "stats": dict(zip(names, target))},
            {"device": "unrelated", "stats": dict(zip(names, (1, 1, 1, 1)))},
        ]

    def test_snapshot_binds_semantic_media_ids(self):
        snapshot = installer_blockstats_snapshot(self._rows())
        self.assertEqual(snapshot["installer-cd"]["rd_bytes"], 100)
        self.assertEqual(snapshot["install-target"]["wr_bytes"], 30)
        self.assertNotIn("unrelated", snapshot)

    def test_snapshot_refuses_missing_duplicate_and_cd_writes(self):
        with self.assertRaisesRegex(QmpError, "omitted installer media"):
            installer_blockstats_snapshot(self._rows()[:1])
        with self.assertRaisesRegex(QmpError, "duplicate"):
            installer_blockstats_snapshot(self._rows() + [self._rows()[0]])
        with self.assertRaisesRegex(QmpError, "read-only installer CD reports writes"):
            installer_blockstats_snapshot(self._rows(cd=(100, 1, 4, 1)))

    def test_snapshot_refuses_malformed_known_role_pairs(self):
        stats = self._rows()[0]["stats"]
        malformed = [
            {"device": "installer-cd-drive", "stats": stats},
            {"node-name": "installer-cd", "stats": stats},
            {"device": "install-target-drive", "node-name": "installer-cd",
             "stats": stats},
            {"device": "installer-cd", "node-name": "installer-cd",
             "stats": stats},
            {"qdev": "installer-cd", "stats": stats},
            {"device": "installer-cd-drive", "node-name": "installer-cd",
             "qdev": "install-target", "stats": stats},
            {"device": "foreign-drive", "node-name": "installer-cd",
             "stats": stats},
            {"device": "installer-cd-drive", "node-name": "foreign-node",
             "stats": stats},
        ]
        for row in malformed:
            with self.subTest(row=row), self.assertRaisesRegex(
                    QmpError, "foreign, missing, swapped, or collided"):
                installer_blockstats_snapshot([row, self._rows()[1]])

    def test_delta_is_same_run_monotonic(self):
        before = installer_blockstats_snapshot(self._rows())
        after = installer_blockstats_snapshot(
            self._rows(cd=(140, 0, 6, 0), target=(25, 90, 3, 8)))
        delta = installer_blockstats_delta(before, after)
        self.assertEqual(delta["installer-cd"]["rd_bytes"], 40)
        self.assertEqual(delta["install-target"]["wr_bytes"], 60)
        with self.assertRaisesRegex(QmpError, "regressed"):
            installer_blockstats_delta(after, before)

    def test_live_backings_bind_paths_and_read_only_roles(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cd, target = root / "cd.iso", root / "target.dsk"
            cd.write_bytes(b"cd"); target.write_bytes(b"target")
            rows = [
                {"node-name": "installer-cd", "file": str(cd), "ro": True},
                {"node-name": "install-target", "file": str(target), "ro": False},
            ]
            result = installer_block_backings(
                rows, installer_cd=str(cd), install_target=str(target))
            self.assertTrue(result["installer-cd"]["readOnly"])
            self.assertFalse(result["install-target"]["readOnly"])
            rows[1]["file"] = str(root / "foreign.dsk")
            with self.assertRaisesRegex(QmpError, "backing differs"):
                installer_block_backings(
                    rows, installer_cd=str(cd), install_target=str(target))

    def test_live_backings_refuse_missing_role_and_writable_cd(self):
        rows = [{"node-name": "installer-cd", "file": "/tmp/cd", "ro": True}]
        with self.assertRaisesRegex(QmpError, "omitted installer media"):
            installer_block_backings(
                rows, installer_cd="/tmp/cd", install_target="/tmp/target")
        rows[0]["ro"] = False
        with self.assertRaisesRegex(QmpError, "backing differs"):
            installer_block_backings(
                rows, installer_cd="/tmp/cd", install_target="/tmp/target")


class RunnerCliCase(unittest.TestCase):
    def test_print_plan_emits_the_fixed_shape(self):
        result = subprocess.run([sys.executable, str(RUNNER), "--print-plan"],
                                capture_output=True, text=True, check=False, timeout=120)
        self.assertEqual(result.returncode, int(Exit.PASS), result.stderr)
        plan = json.loads(result.stdout)
        self.assertEqual(plan["total_epochs"], 4)
        self.assertEqual(plan["arms"], ["q1a", "q1b", "q2"])
        self.assertIn("q2:1", plan["plan"])

    def test_live_run_requires_explicit_campaign_inputs(self):
        result = subprocess.run([sys.executable, str(RUNNER)],
                                capture_output=True, text=True, check=False, timeout=120)
        self.assertNotEqual(result.returncode, 0)
        for flag in ("--campaign-root", "--source", "--qemu-rig", "--nonce"):
            self.assertIn(flag, result.stderr)

    def test_live_run_requires_an_explicit_confirmation(self):
        result = subprocess.run(
            [sys.executable, str(RUNNER), "--campaign-root", "/tmp/none",
             "--source", "/tmp/none", "--qemu-rig", "/tmp/none", "--nonce", "n1"],
            capture_output=True, text=True, check=False, timeout=120)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(LIVE_CONFIRMATION, result.stderr)

    def test_live_execution_refuses_rather_than_half_running(self):
        """Even fully specified and confirmed, the live path is not enabled."""
        result = subprocess.run(
            [sys.executable, str(RUNNER), "--campaign-root", "/tmp/none",
             "--source", "/tmp/none", "--qemu-rig", "/tmp/none", "--nonce", "n1",
             "--confirm", LIVE_CONFIRMATION],
            capture_output=True, text=True, check=False, timeout=120)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("not enabled", result.stderr)

    def test_dry_run_creates_nothing_and_launches_nothing(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "campaign"
            result = subprocess.run(
                [sys.executable, str(RUNNER), "--dry-run",
                 "--campaign-root", str(root), "--source", str(Path(tmp) / "s.dsk"),
                 "--qemu-rig", "/tmp/none", "--nonce", "n1"],
                capture_output=True, text=True, check=False, timeout=120)
            self.assertEqual(result.returncode, int(Exit.PASS), result.stderr)
            payload = json.loads(result.stdout)
            self.assertEqual(payload["mode"], "dry-run")
            self.assertEqual(payload["would_run"]["total_epochs"], 4)
            # Nothing was created: no tree, no clone.
            self.assertFalse(root.exists())


if __name__ == "__main__":
    unittest.main()
