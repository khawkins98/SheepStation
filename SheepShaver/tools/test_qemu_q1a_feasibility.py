#!/usr/bin/env python3
"""Offline lifecycle and fail-closed tests for the Q1a real-driver seam."""
from __future__ import annotations

import dataclasses
import json
from hashlib import sha256
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

from PIL import Image, ImageDraw

E2E = Path(__file__).resolve().parents[1] / "e2e"
sys.path.insert(0, str(E2E))

from run_qemu_memory_persistence import (  # noqa: E402
    Arm, ArmRunResult, CampaignError, ProcessIdentity, ProvenanceError,
)
from run_qemu_q1a_feasibility import (  # noqa: E402
    PausedDeriveHandshake, RealArmDriver, execute_q1a_feasibility,
    _require_q1a_frame_roles, _validated_vnc_endpoint,
)
from sse2e.classic_ui_visual import VmStateEvidence  # noqa: E402
from sse2e.memory_navigation_evidence import ReviewedRegion  # noqa: E402
from sse2e.qemu_ui import QmpError, Screendump, normalized_frame_sha256  # noqa: E402


def _transcript(*, guest=True, frame_count=0):
    raw = [
        ("greeting", {"QMP": {"version": {}}}),
        ("reply", {"return": {}, "id": "cmd-1"}),
    ]
    for index in range(frame_count):
        raw.append(("reply", {"return": {}, "id": f"cmd-{index + 2}"}))
    raw.append(("event", {"event": "SHUTDOWN", "data": {"guest": guest},
                          "timestamp": {"seconds": 2, "microseconds": 0}}))
    return tuple({"sequence": index, "kind": kind, "message": message}
                 for index, (kind, message) in enumerate(raw))


class _Driver:
    def __init__(self, root, *, clean=True, guest=True, gone=True,
                 boundaries=("post-launch", "pre-qmp", "post-qmp", "pre-shutdown"),
                 frame=True, copied_ledger=False, missing_ledger=False,
                 altered_ledger=False, unmatched_frame=False, extra_visual=False):
        self.root = root
        self.clean = clean
        self.guest = guest
        self.gone = gone
        self.boundaries = boundaries
        self.frame = frame
        self.copied_ledger = copied_ledger
        self.missing_ledger = missing_ledger
        self.altered_ledger = altered_ledger
        self.unmatched_frame = unmatched_frame
        self.extra_visual = extra_visual
        self.missing_visual = False
        self.region_fault = None
        self._reviewed_regions = ()

    def derive(self, arm, context):
        self.assert_q1a = arm
        run = self.root / "runs" / "q1a"
        run.mkdir()
        self.clone = run / "derived-source.dsk"
        self.clone.write_bytes(context["source"].read_bytes())
        return self.clone

    def run(self, arm, context):
        ident = ProcessIdentity(17, {"os": {"start": "same"}}, "token")
        frames, visuals = [], []
        requests = [{"sequence": 0, "id": "cmd-1",
                     "execute": "qmp_capabilities", "arguments": {}}]
        if self.frame:
            roles = ("finder-settled", "finder-settled", "apple-menu-held",
                     "control-panels-settled", "control-panels-settled",
                     "memory-item-selected", "memory-panel-settled",
                     "memory-panel-settled")
            for index, role in enumerate(roles, 1):
                path = self.root / "runs" / "q1a" / f"{index}-{role}.ppm"
                image = Image.new("RGB", (640, 480), (100, 100, 160))
                draw = ImageDraw.Draw(image)
                draw.point((index, 470), fill=(index, 0, 0))
                draw.rectangle((40, 40, 500, 56), fill=(190, 190, 190), outline=0)
                draw.rectangle((44, 58, 496, 350), fill=(240, 240, 240))
                for radio, cy in enumerate((100, 134)):
                    draw.ellipse((70, cy - 6, 82, cy + 6), outline=0, width=2)
                    if radio == 0:
                        draw.ellipse((73, cy - 3, 79, cy + 3), fill=0)
                image.save(path)
                command_id = "cmd-99" if self.unmatched_frame and index == 1 else f"cmd-{index + 1}"
                frame = Screendump(
                    path=path, nonce="n1", seq=index,
                    raw_sha256=sha256(path.read_bytes()).hexdigest(),
                    normalized_sha256=normalized_frame_sha256(path), pid=17,
                    start_token="token", epoch=0, step=role,
                    qmp_command_id=command_id)
                frames.append(frame)
                requests.append({"sequence": index, "id": f"cmd-{index + 1}",
                                 "execute": "screendump", "arguments": {"filename": str(
                                     path.with_name("copied.ppm")
                                     if self.copied_ledger and index == 1 else path)}})
                if role == "memory-panel-settled":
                    visuals.append(VmStateEvidence(
                        state="on", frame_nonce="n1", frame_seq=index,
                        frame_normalized_sha256=frame.normalized_sha256,
                        region=(40, 57, 501, 480), reason="fixture"))
            self._reviewed_regions = (
                ReviewedRegion("apple-menu-held", "Control Panels",
                               frames[2].normalized_sha256, (10, 20, 210, 44)),
                ReviewedRegion("memory-item-selected", "Memory",
                               frames[5].normalized_sha256, (10, 20, 210, 44)),
            )
        if self.extra_visual:
            visuals.append(VmStateEvidence(
                state="on", frame_nonce="n1", frame_seq=99,
                frame_normalized_sha256="0" * 64,
                region=(0, 0, 1, 1), reason="extra"))
        if self.altered_ledger:
            requests[0] = dict(requests[0], id="cmd-9")
        self._request_record = None if self.missing_ledger else {
            "schema": "qmp-request-ledger/1", "requests": requests}
        input_id = requests[0]["id"]
        frame_id = frames[0].qmp_command_id if frames else "missing-frame"
        return ArmRunResult(
            run_dir=self.root / "runs" / "q1a", rig_argv=("rig",), rig_env={},
            qmp_messages=_transcript(guest=self.guest, frame_count=len(frames)),
            frames=tuple(frames),
            identities=tuple((name, ident) for name in self.boundaries),
            visuals=tuple(visuals),
            exit_info={"process_gone": {"gone": self.gone},
                       "native_input_frame_receipt": {
                           "verdict": "AUTHENTIC", "input_command_id": input_id,
                           "frame_command_id": frame_id,
                           "frame_step": "apple-menu-held"}}, clean=self.clean,
            cleanup_note="forced" if not self.clean else "")

    def request_record(self):
        return self._request_record

    def reviewed_regions(self):
        return self._reviewed_regions


class Q1aFeasibilityCase(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.base = Path(self.temp.name)
        self.source = self.base / "source.dsk"
        self.source.write_bytes(b"offline-fixture")
        self.root = self.base / "q1a"

    def tearDown(self):
        self.temp.cleanup()

    def config(self):
        return {"root": self.root, "source": self.source, "nonce": "n1"}

    def manifest(self):
        return json.loads((self.root / "q1a-feasibility-manifest.json").read_text())

    def test_complete_q1a_is_sealed_but_never_claims_campaign_acceptance(self):
        result = execute_q1a_feasibility(self.config(), _Driver(self.root))
        self.assertTrue(result["driver_completed"])
        sealed = self.manifest()
        self.assertFalse(sealed["acceptance_eligible"])
        self.assertEqual(sealed["campaign_verdict"], "NOT_RUN")
        self.assertEqual(sealed["scope"], "Q1a feasibility only")
        self.assertEqual(sealed["q1a_readiness"], "INCONCLUSIVE")
        self.assertTrue(sealed["artifacts"]["lifecycle"]["shutdown_seen"])
        self.assertEqual(sealed["artifacts"]["qmp_request_reply_frame_joins"]["requests"], 9)
        self.assertEqual(sealed["qmp_artifacts"]["inbound"]["manifest"],
                         "q1a-qmp-inbound.json")
        self.assertEqual(sealed["qmp_artifacts"]["outbound"]["manifest"],
                         "q1a-qmp-outbound.json")
        digest = (self.root / "q1a-feasibility-manifest.json.sha256").read_text()
        self.assertIn(sha256((self.root / "q1a-feasibility-manifest.json").read_bytes()).hexdigest(),
                      digest)

    def test_host_shutdown_attribution_fails_and_seals_incomplete(self):
        with self.assertRaisesRegex(ProvenanceError, "lifecycle is inadmissible"):
            execute_q1a_feasibility(self.config(), _Driver(self.root, guest=False))
        sealed = self.manifest()
        self.assertFalse(sealed["driver_completed"])
        self.assertEqual(sealed["error"]["type"], "ProvenanceError")
        self.assertFalse(sealed["acceptance_eligible"])

    def test_forced_cleanup_is_inconclusive_and_seals_incomplete(self):
        with self.assertRaisesRegex(CampaignError, "did not end cleanly"):
            execute_q1a_feasibility(self.config(), _Driver(self.root, clean=False))
        self.assertEqual(self.manifest()["error"]["type"], "CampaignError")

    def test_missing_exact_pid_disappearance_is_refused(self):
        with self.assertRaisesRegex(ProvenanceError, "process-disappearance"):
            execute_q1a_feasibility(self.config(), _Driver(self.root, gone=False))

    def test_missing_identity_boundary_is_refused(self):
        with self.assertRaisesRegex(ProvenanceError, "identity boundaries"):
            execute_q1a_feasibility(
                self.config(), _Driver(self.root, boundaries=("post-launch",)))

    def test_cli_has_no_live_entry_point(self):
        runner = E2E / "run_qemu_q1a_feasibility.py"
        completed = subprocess.run([sys.executable, str(runner)],
                                   capture_output=True, text=True, check=False, timeout=120)
        self.assertEqual(completed.returncode, 2)
        self.assertIn("CLI execution is disabled", completed.stderr)

    def test_copied_request_ledger_is_refused_by_frame_path(self):
        with self.assertRaisesRegex(QmpError, "path does not match request"):
            execute_q1a_feasibility(
                self.config(), _Driver(self.root, frame=True, copied_ledger=True))

    def test_frame_request_reply_and_visual_are_consumed_one_to_one(self):
        result = execute_q1a_feasibility(
            self.config(), _Driver(self.root, frame=True))
        artifacts = result["artifacts"]
        self.assertEqual(artifacts["qmp_request_reply_frame_joins"]["frames"], 8)
        self.assertEqual(len(artifacts["verified_frames"]), 8)
        self.assertEqual(len(artifacts["visual_consumption"]), 2)
        self.assertTrue(artifacts["semantic_calibration"]["ready"])

    def test_missing_and_altered_request_ledgers_are_refused(self):
        with self.assertRaisesRegex(QmpError, "invalid shape"):
            execute_q1a_feasibility(
                self.config(), _Driver(self.root, missing_ledger=True))
        self.root = self.base / "q1a-altered"
        with self.assertRaisesRegex(QmpError, "duplicate QMP request"):
            execute_q1a_feasibility(
                self.config(), _Driver(self.root, altered_ledger=True))

    def test_extra_visual_is_refused(self):
        with self.assertRaisesRegex(ProvenanceError, "visual count"):
            execute_q1a_feasibility(
                self.config(), _Driver(self.root, extra_visual=True))

    def test_missing_final_visual_is_refused(self):
        driver = _Driver(self.root)
        original = driver.run
        def run(*args, **kwargs):
            result = original(*args, **kwargs)
            return dataclasses.replace(result, visuals=result.visuals[:-1])
        driver.run = run
        with self.assertRaisesRegex(ProvenanceError, "visual count"):
            execute_q1a_feasibility(self.config(), driver)

    def test_missing_or_wrong_reviewed_regions_are_refused(self):
        driver = _Driver(self.root)
        driver.reviewed_regions = lambda: ()
        with self.assertRaisesRegex(ProvenanceError, "semantic calibration"):
            execute_q1a_feasibility(self.config(), driver)
        self.root = self.base / "q1a-wrong-region"
        driver = _Driver(self.root)
        original = driver.reviewed_regions
        driver.reviewed_regions = lambda: (
            dataclasses.replace(original()[0], label="Not Control Panels"),
            original()[1],
        )
        with self.assertRaisesRegex(ProvenanceError, "semantic calibration"):
            execute_q1a_feasibility(self.config(), driver)

    def test_unmatched_frame_is_refused(self):
        with self.assertRaisesRegex(QmpError, "unmatched QMP id"):
            execute_q1a_feasibility(
                self.config(), _Driver(self.root, frame=True, unmatched_frame=True))


class HandshakeCase(unittest.TestCase):
    def test_vnc_endpoint_requires_exact_loopback_port_and_command(self):
        fields = {"vnc_enabled": "yes", "vnc_host": "127.0.0.1",
                  "vnc_port": "5997", "vnc_display": "97",
                  "qemu_command_composed": "qemu -vnc 127.0.0.1:97"}
        self.assertEqual(_validated_vnc_endpoint(fields), ("127.0.0.1", 5997))
        for change, message in (
                ({"vnc_host": "0.0.0.0"}, "loopback"),
                ({"vnc_port": "5899", "vnc_display": "-1"}, "unsafe"),
                ({"vnc_port": "not-a-port"}, "malformed"),
                ({"vnc_display": "96"}, "inconsistent"),
                ({"qemu_command_composed": "qemu -vnc 127.0.0.1:98"}, "does not bind"),
                ({"qemu_command_composed": "qemu -vnc 127.0.0.1:97 -vnc 127.0.0.1:97"},
                 "does not bind")):
            with self.subTest(change=change), self.assertRaisesRegex(ProvenanceError, message):
                _validated_vnc_endpoint({**fields, **change})

    def test_real_driver_requires_exact_eight_frame_roles(self):
        from types import SimpleNamespace
        roles = ("finder-settled", "finder-settled", "apple-menu-held",
                 "control-panels-settled", "control-panels-settled",
                 "memory-item-selected", "memory-panel-settled",
                 "memory-panel-settled")
        _require_q1a_frame_roles(tuple(SimpleNamespace(step=role) for role in roles))
        with self.assertRaisesRegex(ProvenanceError, "frame roles"):
            _require_q1a_frame_roles(tuple(SimpleNamespace(step=role) for role in roles[:-1]))

    def test_decision_is_exclusive_and_callback_is_not_self_authorizing(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            handshake = PausedDeriveHandshake(root, timeout=1)
            env = handshake.prepare()
            record = root / "derive-record.txt"
            record.write_text("clone_snapshot=off\n")
            process = subprocess.Popen(
                [str(handshake.executable), str(record)], env={**__import__("os").environ, **env})
            self.assertEqual(handshake.wait_for_request(root), record.resolve())
            self.assertIsNone(process.poll(), "callback must remain blocked before authorization")
            handshake.authorize()
            self.assertEqual(process.wait(timeout=2), 0)
            with self.assertRaises(FileExistsError):
                handshake.authorize()

    def test_real_driver_rejects_every_non_q1a_arm(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            driver = RealArmDriver(
                qemu_rig=root / "rig", source=root / "source", root=root,
                nonce="n1", qemu_binary={}, navigator=object())
            with self.assertRaisesRegex(ProvenanceError, "Q1a-only"):
                driver.derive(Arm.Q1B, {"root": root})
            with self.assertRaisesRegex(ProvenanceError, "Q1a-only"):
                driver.run(Arm.Q2, {"root": root})

    def test_real_driver_requires_exact_simpletrace_authority(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp); schema = root / "schema"; events = root / "events"
            schema.write_bytes(b"schema"); events.write_bytes(b"events")
            authority = {
                "backend": "simple", "schema_path": str(schema),
                "schema_sha256": sha256(schema.read_bytes()).hexdigest(),
                "events_path": str(events),
                "events_sha256": sha256(events.read_bytes()).hexdigest(),
                "qemu_sha256": "a" * 64, "adb_addr": 3, "adb_handler": 2,
            }
            driver = RealArmDriver(
                qemu_rig=root / "rig", source=root / "source", root=root,
                nonce="n1", qemu_binary={"sha256": "a" * 64}, navigator=object(),
                trace_authority=authority)
            self.assertEqual(driver._trace_config(),
                             (events.resolve(), root.resolve() / "runs" / "q1a" /
                              "trace.log"))
            driver.trace_authority["backend"] = "log"
            with self.assertRaisesRegex(ProvenanceError, "simpletrace"):
                driver._trace_config()


if __name__ == "__main__":
    unittest.main()
