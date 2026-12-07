#!/usr/bin/env python3
from __future__ import annotations

import json
import hashlib
from pathlib import Path
import sys
import tempfile
import unittest

E2E = Path(__file__).resolve().parents[1] / "e2e"
sys.path.insert(0, str(E2E))

from sse2e.q1a_review_handshake import (  # noqa: E402
    ReviewHandshakeError, held_menu_response_record, make_held_menu_request,
    make_request, publish_held_menu_request, publish_held_menu_response,
    publish_review_request,
    publish_review_response, response_record, wait_for_review_response,
    wait_for_held_menu_response,
)


class Q1aReviewHandshakeCase(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.root = Path(self.temp.name)
        self.request = make_request(
            nonce="0123456789abcdef", pid=17, start_token="boot-token", epoch=0,
            frame_seq=3, frame_normalized_sha256="a" * 64,
            frame_width=640, frame_height=480, role="apple-menu-held",
            allowed_label="Control Panels")
        self.request_path = self.root / "request.json"
        self.response_path = self.root / "response.json"
        publish_review_request(self.request_path, self.request)

    def tearDown(self):
        self.temp.cleanup()

    def held_frame(self):
        from PIL import Image
        path = self.root / "held.png"
        image = Image.new("RGB", (640, 480), "white")
        image.save(path)
        path.chmod(0o444)
        return (hashlib.sha256(path.read_bytes()).hexdigest(),
                hashlib.sha256(image.tobytes()).hexdigest())

    def test_exact_response_returns_frame_bound_region(self):
        publish_review_response(self.response_path, self.request, (10, 20, 110, 40))
        region = wait_for_review_response(
            self.request_path, self.response_path, self.request,
            timeout=0.1, poll_interval=0.001)
        self.assertEqual(region.role, "apple-menu-held")
        self.assertEqual(region.label, "Control Panels")
        self.assertEqual(region.frame_normalized_sha256, "a" * 64)
        self.assertEqual(region.bounds, (10, 20, 110, 40))

    def test_publication_refuses_replacement_and_symlink(self):
        with self.assertRaisesRegex(ReviewHandshakeError, "replace"):
            publish_review_request(self.request_path, self.request)
        target = self.root / "target"
        target.write_text("decoy")
        link = self.root / "linked-response.json"
        link.symlink_to(target)
        with self.assertRaises(ReviewHandshakeError):
            publish_review_response(link, self.request, (1, 1, 2, 2))

    def test_response_refuses_mismatch_extra_duplicate_and_bad_bounds(self):
        cases = []
        mismatch = response_record(self.request, (1, 1, 2, 2)); mismatch["pid"] = 18
        cases.append(json.dumps(mismatch))
        extra = response_record(self.request, (1, 1, 2, 2)); extra["verdict"] = "yes"
        cases.append(json.dumps(extra))
        normal = json.dumps(response_record(self.request, (1, 1, 2, 2)))
        cases.append(normal[:-1] + ',"pid":17}')
        bad = response_record(self.request, (1, 1, 2, 2)); bad["bounds"] = [0, 0, 641, 1]
        cases.append(json.dumps(bad))
        boolean = response_record(self.request, (1, 1, 2, 2)); boolean["bounds"] = [True, 1, 2, 2]
        cases.append(json.dumps(boolean))
        for index, payload in enumerate(cases):
            path = self.root / f"bad-{index}.json"
            path.write_text(payload)
            path.chmod(0o444)
            with self.subTest(index=index), self.assertRaises(ReviewHandshakeError):
                wait_for_review_response(self.request_path, path, self.request,
                                         timeout=0.1, poll_interval=0.001)

    def test_invalid_role_label_and_timeout_fail_closed(self):
        with self.assertRaisesRegex(ReviewHandshakeError, "role/label"):
            make_request(
                nonce="n", pid=1, start_token="t", epoch=0, frame_seq=0,
                frame_normalized_sha256="b" * 64, frame_width=1, frame_height=1,
                role="apple-menu-held", allowed_label="Anything")
        now = [0.0]
        def clock(): return now[0]
        def sleep(delay): now[0] += delay
        with self.assertRaisesRegex(ReviewHandshakeError, "timed out"):
            wait_for_review_response(
                self.request_path, self.response_path, self.request,
                timeout=0.01, poll_interval=0.002, clock=clock, sleep=sleep)

    def test_request_replacement_during_wait_is_rejected(self):
        now = [0.0]
        def clock(): return now[0]
        def sleep(delay):
            if not self.response_path.exists():
                original = self.request_path.read_bytes()
                self.request_path.unlink()
                self.request_path.write_bytes(original)
                self.request_path.chmod(0o444)
                publish_review_response(
                    self.response_path, self.request, (1, 1, 2, 2))
            now[0] += delay
        with self.assertRaisesRegex(ReviewHandshakeError, "replaced"):
            wait_for_review_response(
                self.request_path, self.response_path, self.request,
                timeout=0.01, poll_interval=0.002, clock=clock, sleep=sleep)

    def test_held_menu_response_binds_origin_frame_and_unique_label(self):
        raw, normalized = self.held_frame()
        request = make_held_menu_request(
            nonce="menu-nonce", pid=23, start_token="lease-start", epoch=1,
            frame_seq=9, frame_file="held.png", frame_raw_sha256=raw,
            frame_normalized_sha256=normalized,
            frame_width=640, frame_height=480,
            role="paging-volume-menu-held", allowed_label="FileMappingProbe",
            origin_bounds=(200, 100, 340, 120))
        request_path = self.root / "held-request.json"
        response_path = self.root / "held-response.json"
        publish_held_menu_request(request_path, request)
        publish_held_menu_response(response_path, request, (190, 140, 350, 160))
        region = wait_for_held_menu_response(
            request_path, response_path, request,
            timeout=0.1, poll_interval=0.001)
        self.assertEqual(region.label, "FileMappingProbe")
        self.assertEqual(region.bounds, (190, 140, 350, 160))
        self.assertEqual(json.loads(request_path.read_text())["origin_bounds"],
                         [200, 100, 340, 120])

    def test_held_menu_rejects_ambiguous_label_stale_origin_and_replay(self):
        raw, normalized = self.held_frame()
        with self.assertRaisesRegex(ReviewHandshakeError, "role/label"):
            make_held_menu_request(
                nonce="n", pid=1, start_token="s", epoch=0, frame_seq=0,
                frame_file="held.png", frame_raw_sha256=raw,
                frame_normalized_sha256=normalized, frame_width=640,
                frame_height=480, role="paging-volume-menu-held",
                allowed_label="untitled", origin_bounds=(1, 1, 2, 2))
        request = make_held_menu_request(
            nonce="n", pid=1, start_token="s", epoch=0, frame_seq=0,
            frame_file="held.png", frame_raw_sha256=raw,
            frame_normalized_sha256=normalized, frame_width=640,
            frame_height=480, role="special-menu-held", allowed_label="Restart",
            origin_bounds=(200, 0, 260, 20))
        request_path = self.root / "restart-request.json"
        response_path = self.root / "restart-response.json"
        publish_held_menu_request(request_path, request)
        stale = held_menu_response_record(request, (200, 100, 320, 120))
        stale["origin_bounds"] = [201, 0, 261, 20]
        response_path.write_text(json.dumps(stale))
        response_path.chmod(0o444)
        with self.assertRaisesRegex(ReviewHandshakeError, "origin_bounds"):
            wait_for_held_menu_response(
                request_path, response_path, request,
                timeout=0.1, poll_interval=0.001)
        with self.assertRaisesRegex(ReviewHandshakeError, "replace"):
            publish_held_menu_request(request_path, request)

    def test_held_menu_rejects_frame_replacement_or_mutation(self):
        raw, normalized = self.held_frame()
        request = make_held_menu_request(
            nonce="n", pid=1, start_token="s", epoch=0, frame_seq=0,
            frame_file="held.png", frame_raw_sha256=raw,
            frame_normalized_sha256=normalized, frame_width=640,
            frame_height=480, role="special-menu-held", allowed_label="Restart",
            origin_bounds=(200, 1, 260, 20))
        request_path = self.root / "mutation-request.json"
        response_path = self.root / "mutation-response.json"
        publish_held_menu_request(request_path, request)
        publish_held_menu_response(response_path, request, (200, 100, 320, 120))
        frame = self.root / "held.png"
        frame.chmod(0o644)
        frame.write_bytes(frame.read_bytes() + b"changed")
        frame.chmod(0o444)
        with self.assertRaisesRegex(ReviewHandshakeError, "raw hash"):
            wait_for_held_menu_response(
                request_path, response_path, request,
                timeout=0.1, poll_interval=0.001)

    def test_held_menu_rejects_ambiguous_match_attestation(self):
        raw, normalized = self.held_frame()
        request = make_held_menu_request(
            nonce="n", pid=1, start_token="s", epoch=0, frame_seq=0,
            frame_file="held.png", frame_raw_sha256=raw,
            frame_normalized_sha256=normalized, frame_width=640,
            frame_height=480, role="paging-volume-menu-held",
            allowed_label="FileMappingProbe", origin_bounds=(200, 100, 340, 120))
        request_path = self.root / "ambiguous-request.json"
        response_path = self.root / "ambiguous-response.json"
        publish_held_menu_request(request_path, request)
        response = held_menu_response_record(request, (190, 140, 350, 160))
        response["match_count"] = 2
        response_path.write_text(json.dumps(response))
        response_path.chmod(0o444)
        with self.assertRaisesRegex(ReviewHandshakeError, "exactly one"):
            wait_for_held_menu_response(
                request_path, response_path, request,
                timeout=0.1, poll_interval=0.001)


if __name__ == "__main__":
    unittest.main()
