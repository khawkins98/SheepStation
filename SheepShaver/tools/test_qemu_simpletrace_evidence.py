#!/usr/bin/env python3
import struct
import hashlib
from pathlib import Path
import sys
import tempfile
from types import SimpleNamespace
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "e2e"))
from sse2e.qemu_simpletrace_evidence import (HEADER_EVENT_ID, HEADER_MAGIC,
    DROPPED_EVENT_ID, SimpletraceEvidenceError, collect_input_receipt,
    collect_extended_input_receipt, collect_qmp_bound_input_receipt)


SCHEMA = b'''\
input_event_btn(int conidx, const char *btn, bool down) ""
input_event_sync(void) ""
adb_device_mouse_readreg(int reg, uint8_t val0, uint8_t val1) ""
cuda_packet_send(int len) ""
cuda_packet_send_data(int i, const uint8_t data) ""
cuda_data_recv(uint8_t data) ""
'''

EXTENDED_SCHEMA = b'''\
input_event_btn(int conidx, const char *btn, bool down) ""
input_event_sync(void) ""
adb_device_mouse_readreg(int addr, int handler, int reg, int olen, uint8_t val0, uint8_t val1) ""
cuda_packet_send(uint64_t generation, int len) ""
cuda_packet_send_data(uint64_t generation, int i, int len, const uint8_t data) ""
cuda_data_recv(uint64_t generation, int i, int len, uint8_t data, bool tip, bool tack, bool treq) ""
qmp_enter_input_send_event(const char *json) ""
qmp_exit_input_send_event(const char *result, bool succeeded) ""
qmp_enter_screendump(const char *json) ""
qmp_exit_screendump(const char *result, bool succeeded) ""
'''


def u64(value): return struct.pack("=Q", value)
def mapping(event_id, name):
    raw = name.encode()
    return u64(0) + u64(event_id) + struct.pack("=L", len(raw)) + raw


def event(event_id, pid, *args):
    payload = b""
    for arg in args:
        if isinstance(arg, str):
            raw = arg.encode(); payload += struct.pack("=L", len(raw)) + raw
        else: payload += u64(arg)
    return u64(1) + struct.pack("=QQII", event_id, event_id * 10, 24 + len(payload), pid) + payload


def trace(*, pid=17, drop=False, extra=False, mismatch=False):
    names = [line.decode().split("(", 1)[0] for line in SCHEMA.splitlines()]
    ids = {name: i + 1 for i, name in enumerate(names)}
    out = struct.pack("=QQQ", HEADER_EVENT_ID, HEADER_MAGIC, 4)
    out += b"".join(mapping(ids[name], name) for name in names)
    def add(name, *args):
        nonlocal out
        out += event(ids[name], pid, *args)
    def report(down):
        add("input_event_btn", 0, "left", int(down)); add("input_event_sync")
        b0 = 0 if down else 0x80
        add("adb_device_mouse_readreg", 0, b0, 0x80)
        packet = [0, 0x40, 0x3c, b0, 0x80]
        add("cuda_packet_send", len(packet))
        for i, byte in enumerate(packet): add("cuda_packet_send_data", i, byte)
        if extra: add("cuda_packet_send", 2)
        for i, byte in enumerate(packet):
            add("cuda_data_recv", byte ^ (1 if mismatch and i == 2 else 0))
    report(True); report(False)
    if drop:
        out += u64(1) + struct.pack("=QQIIQ", DROPPED_EVENT_ID, 999, 32, pid, 1)
    return out


def extended_trace(*, pid=17, fault=None):
    names = [line.decode().split("(", 1)[0] for line in EXTENDED_SCHEMA.splitlines()]
    ids = {name: i + 1 for i, name in enumerate(names)}
    out = struct.pack("=QQQ", HEADER_EVENT_ID, HEADER_MAGIC, 4)
    out += b"".join(mapping(ids[name], name) for name in names)
    def add(name, *args):
        nonlocal out
        out += event(ids[name], pid, *args)
    def report(down, generation):
        add("input_event_btn", 0, "left", int(down)); add("input_event_sync")
        b0 = 0 if down else 0x80; packet = [0, 0x40, 0x3c, b0, 0x80]
        add("adb_device_mouse_readreg", 3, 2, 0, 2, b0, 0x80)
        add("cuda_packet_send", generation, len(packet))
        for i, byte in enumerate(packet):
            gen = generation + 1 if fault == "overwrite" and i == 2 else generation
            add("cuda_packet_send_data", gen, i, len(packet), byte)
        for i, byte in enumerate(packet):
            treq = int(i != len(packet) - 1)
            tack = (i + (1 if down else 0)) & 1
            if fault == "treq" and i == 2: treq = 0
            add("cuda_data_recv", generation, i, len(packet), byte, 1, tack, treq)
    report(True, 7); report(False, 7 if fault == "reset" else 8)
    if fault == "extra": add("cuda_packet_send", 9, 2)
    return out


def qmp_trace(*, pid=17, failed=False):
    names = [line.decode().split("(", 1)[0] for line in EXTENDED_SCHEMA.splitlines()]
    ids = {name: i + 1 for i, name in enumerate(names)}
    out = struct.pack("=QQQ", HEADER_EVENT_ID, HEADER_MAGIC, 4)
    out += b"".join(mapping(ids[name], name) for name in names)
    def add(name, *args):
        nonlocal out
        out += event(ids[name], pid, *args)
    def cycle(down, generation, input_json, frame_json):
        add("qmp_enter_input_send_event", input_json)
        add("input_event_btn", 0, "left", int(down)); add("input_event_sync")
        add("qmp_exit_input_send_event", "error" if failed else "{}", 0 if failed else 1)
        b0 = 0 if down else 0x80; packet = [0, 0x40, 0x3c, b0, 0x80]
        add("adb_device_mouse_readreg", 3, 2, 0, 2, b0, 0x80)
        add("cuda_packet_send", generation, len(packet))
        for i, byte in enumerate(packet): add("cuda_packet_send_data", generation, i, len(packet), byte)
        for i, byte in enumerate(packet): add("cuda_data_recv", generation, i, len(packet), byte, 1, i & 1, int(i < 4))
        add("qmp_enter_screendump", frame_json)
        add("qmp_exit_screendump", "{}", 1)
    cycle(True, 7, '{"events":[{"type":"btn","data":{"down":true,"button":"left"}}]}',
          '{"filename":"held.ppm"}')
    cycle(False, 8, '{"events":[{"type":"btn","data":{"down":false,"button":"left"}}]}',
          '{"filename":"after.ppm"}')
    return out


class TestSimpletraceEvidence(unittest.TestCase):
    def collect(self, blob, schema=SCHEMA, pid=17):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); trace_path = root / "trace.bin"; schema_path = root / "events"
            trace_path.write_bytes(blob); schema_path.write_bytes(schema)
            return collect_input_receipt(trace_path, schema_path, expected_pid=pid)

    def test_stock_schema_is_truthfully_inconclusive(self):
        receipt = self.collect(trace())
        self.assertEqual(receipt.verdict, "INCONCLUSIVE")
        self.assertIn("adb_device_mouse_readreg.olen", receipt.missing_authority)
        self.assertIn("cuda_data_recv.tip", receipt.missing_authority)
        self.assertEqual(receipt.report_count, 2)

    def test_dropped_event_is_refused(self):
        with self.assertRaisesRegex(SimpletraceEvidenceError, "Dropped_Event"):
            self.collect(trace(drop=True))

    def test_extra_or_intervening_join_is_refused(self):
        with self.assertRaisesRegex(SimpletraceEvidenceError, "ambiguous"):
            self.collect(trace(extra=True))

    def test_mismatched_payload_is_refused(self):
        with self.assertRaisesRegex(SimpletraceEvidenceError, "payloads differ"):
            self.collect(trace(mismatch=True))

    def test_packet_must_match_adb_report(self):
        blob = trace()
        # Change the first ADB val1 without changing either CUDA copy.
        needle = event(3, 17, 0, 0, 0x80)
        replacement = event(3, 17, 0, 0, 0x81)
        self.assertEqual(blob.count(needle), 1)
        with self.assertRaisesRegex(SimpletraceEvidenceError, "ADB report"):
            self.collect(blob.replace(needle, replacement))

    def test_split_or_wrong_process_authority_is_refused(self):
        with self.assertRaisesRegex(SimpletraceEvidenceError, "process authority"):
            self.collect(trace(pid=18), pid=17)

    def test_missing_schema_authority_is_not_synthesized(self):
        receipt = self.collect(trace())
        self.assertFalse(any(name.endswith(".data") for name in receipt.missing_authority))
        self.assertGreater(len(receipt.missing_authority), 4)

    def test_truncation_and_duplicate_mapping_fail_closed(self):
        with self.assertRaisesRegex(SimpletraceEvidenceError, "truncated"):
            self.collect(trace()[:-1])
        blob = trace() + mapping(1, "input_event_btn")
        with self.assertRaisesRegex(SimpletraceEvidenceError, "duplicate"):
            self.collect(blob)

    def collect_extended(self, blob, schema=EXTENDED_SCHEMA):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); trace_path = root / "trace.bin"; schema_path = root / "events"
            trace_path.write_bytes(blob); schema_path.write_bytes(schema)
            return collect_extended_input_receipt(
                trace_path, schema_path, expected_pid=17,
                expected_schema_sha256=hashlib.sha256(schema).hexdigest(),
                expected_adb_addr=3, expected_adb_handler=2)

    def test_extended_schema_authenticates_exact_delivery(self):
        receipt = self.collect_extended(extended_trace())
        self.assertEqual(receipt.verdict, "AUTHENTIC")
        self.assertEqual(receipt.generations, (7, 8))

    def test_extended_generation_reset_or_overwrite_is_refused(self):
        with self.assertRaisesRegex(SimpletraceEvidenceError, "generation"):
            self.collect_extended(extended_trace(fault="reset"))
        with self.assertRaisesRegex(SimpletraceEvidenceError, "identity"):
            self.collect_extended(extended_trace(fault="overwrite"))

    def test_extended_drop_extra_and_bad_handshake_are_refused(self):
        with self.assertRaisesRegex(SimpletraceEvidenceError, "extra"):
            self.collect_extended(extended_trace(fault="extra"))
        with self.assertRaisesRegex(SimpletraceEvidenceError, "TREQ"):
            self.collect_extended(extended_trace(fault="treq"))

    def test_extended_schema_is_preregistered_and_exact(self):
        bad = EXTENDED_SCHEMA.replace(b"bool treq", b"int treq")
        with self.assertRaisesRegex(SimpletraceEvidenceError, "schema differs"):
            with tempfile.TemporaryDirectory() as directory:
                root = Path(directory); trace_path = root / "t"; schema_path = root / "s"
                trace_path.write_bytes(extended_trace()); schema_path.write_bytes(bad)
                collect_extended_input_receipt(
                    trace_path, schema_path, expected_pid=17,
                    expected_schema_sha256=hashlib.sha256(EXTENDED_SCHEMA).hexdigest(),
                    expected_adb_addr=3, expected_adb_handler=2)

    def test_qmp_native_order_binds_requests_consumption_and_frames(self):
        requests = {"schema": "qmp-request-ledger/1", "requests": [
            {"id": "in-down", "execute": "input-send-event", "arguments":
             {"events": [{"type": "btn", "data": {"down": True, "button": "left"}}]}},
            {"id": "held", "execute": "screendump", "arguments": {"filename": "held.ppm"}},
            {"id": "in-up", "execute": "input-send-event", "arguments":
             {"events": [{"type": "btn", "data": {"down": False, "button": "left"}}]}},
            {"id": "after", "execute": "screendump", "arguments": {"filename": "after.ppm"}},
        ]}
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory); t = root / "t"; s = root / "s"
            t.write_bytes(qmp_trace()); s.write_bytes(EXTENDED_SCHEMA)
            frames = (SimpleNamespace(step="apple-menu-held", qmp_command_id="held"),)
            receipt = collect_qmp_bound_input_receipt(
                t, s, expected_pid=17,
                expected_schema_sha256=hashlib.sha256(EXTENDED_SCHEMA).hexdigest(),
                expected_adb_addr=3, expected_adb_handler=2,
                request_record=requests, frames=frames)
            self.assertEqual(receipt.verdict, "AUTHENTIC")
            t.write_bytes(qmp_trace(failed=True))
            with self.assertRaisesRegex(SimpletraceEvidenceError, "exit failed"):
                collect_qmp_bound_input_receipt(
                    t, s, expected_pid=17,
                    expected_schema_sha256=hashlib.sha256(EXTENDED_SCHEMA).hexdigest(),
                    expected_adb_addr=3, expected_adb_handler=2,
                    request_record=requests, frames=frames)


if __name__ == "__main__": unittest.main()
