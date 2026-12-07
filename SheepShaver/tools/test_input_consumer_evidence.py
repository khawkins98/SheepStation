#!/usr/bin/env python3
from dataclasses import replace
from pathlib import Path
import sys, unittest
sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "e2e"))
from sse2e.input_consumer_evidence import (ConsumerLedgerEvent,
    InputConsumerEvidenceError, verify_held_menu_consumer)


def ev(n, kind, **kw):
    base = dict(action_id="menu", plan_sha256="f"*64, nonce="n", pid=7,
                start_token="s", epoch=1, qemu_sha256="e"*64,
                qemu_version="11.0.2", machine="mac99", adb_mouse_count=1,
                adb_handler=2, trace_backend="log", trace_stream_id="stderr-1",
                trace_schema_sha256="d"*64, guest_system_version="9.2.2",
                guest_rom_sha256="c"*64)
    base.update(kw)
    return ConsumerLedgerEvent(n, kind, **base)


def valid():
    rows=[]; n=1; region=(1,2,20,30)
    def add(kind, **kw):
        nonlocal n
        rows.append(ev(n, kind, **kw)); n += 1
    def frame(kind, h, q):
        add(kind, frame_normalized_sha256=h*64, reviewed_region=region,
            region_sha256=q*64, qmp_command_id=kind, qmp_frame_path=kind+".ppm")
    def report(down):
        b0=0x00 if down else 0x80; packet=[0,0x40,0x3c,b0,0x80]
        add("input-button", button_down=down); add("input-sync")
        add("adb-read", adb_reg=0, adb_olen=2, adb_byte0=b0, adb_byte1=0x80)
        add("cuda-packet-send", packet_length=len(packet))
        for i,b in enumerate(packet): add("cuda-packet-send-data", packet_index=i, packet_byte=b)
        for i,b in enumerate(packet): add("cuda-data-recv", packet_index=i, packet_byte=b)
    frame("frame-before","a","1"); report(True); frame("frame-held","b","2")
    report(False); frame("frame-after","c","1")
    return rows


class TestEvidence(unittest.TestCase):
    def verify(self, rows):
        return verify_held_menu_consumer(
            rows, action_id="menu", preregistered_plan_sha256="f"*64,
            preregistered_qemu_sha256="e"*64,
            preregistered_qemu_version="11.0.2",
            preregistered_machine="mac99",
            preregistered_trace_schema_sha256="d"*64,
            preregistered_guest_system_version="9.2.2",
            preregistered_guest_rom_sha256="c"*64)

    def test_complete_native_cuda_delivery(self):
        self.assertTrue(self.verify(valid()).proves_guest_report_consumption)

    def test_autopoll_read_alone_and_empty_stale_read_rejected(self):
        rows=valid(); del rows[4:15]
        with self.assertRaises(InputConsumerEvidenceError): self.verify(rows)
        rows=valid(); rows[3]=replace(rows[3], adb_olen=0)
        with self.assertRaisesRegex(InputConsumerEvidenceError,"nonempty"): self.verify(rows)

    def test_unmatched_or_incomplete_payload_rejected(self):
        rows=valid(); rows[14]=replace(rows[14], packet_byte=0xff)
        with self.assertRaisesRegex(InputConsumerEvidenceError,"do not match"): self.verify(rows)
        rows=valid(); del rows[14]
        with self.assertRaises(InputConsumerEvidenceError): self.verify(rows)

    def test_wrong_handler_version_topology_rejected(self):
        for field,value in (("adb_handler",4),("qemu_version","9.2.2"),("machine","g3beige"),("adb_mouse_count",2)):
            rows=[replace(r, **{field:value}) for r in valid()]
            with self.assertRaises(InputConsumerEvidenceError): self.verify(rows)

    def test_qemu_and_guest_version_domains_cannot_be_substituted(self):
        rows=[replace(r, qemu_version="9.2.2", guest_system_version="11.0.2")
              for r in valid()]
        with self.assertRaisesRegex(InputConsumerEvidenceError,"preregistration"):
            self.verify(rows)
        rows=[replace(r, trace_schema_sha256="b"*64) for r in valid()]
        with self.assertRaisesRegex(InputConsumerEvidenceError,"preregistration"):
            self.verify(rows)

    def test_split_stream_and_reordered_sequence_rejected(self):
        rows=valid(); rows[10]=replace(rows[10], trace_stream_id="other")
        with self.assertRaisesRegex(InputConsumerEvidenceError,"mixes QEMU"): self.verify(rows)
        rows=valid(); rows[10]=replace(rows[10], ordinal=999)
        with self.assertRaisesRegex(InputConsumerEvidenceError,"increasing native"): self.verify(rows)

    def test_frame_identity_and_transition_controls(self):
        rows=valid(); rows[-1]=replace(rows[-1], qmp_command_id="frame-before")
        with self.assertRaisesRegex(InputConsumerEvidenceError,"unique QMP"): self.verify(rows)
        rows=valid(); held=next(i for i,r in enumerate(rows) if r.kind=="frame-held")
        rows[held]=replace(rows[held], region_sha256="1"*64)
        with self.assertRaisesRegex(InputConsumerEvidenceError,"no framebuffer"): self.verify(rows)

    def test_button_polarity_and_plan_identity(self):
        rows=valid(); rows[1]=replace(rows[1], button_down=False)
        with self.assertRaisesRegex(InputConsumerEvidenceError,"polarity"): self.verify(rows)
        rows=valid(); rows[3]=replace(rows[3], plan_sha256="0"*64)
        with self.assertRaisesRegex(InputConsumerEvidenceError,"preregistered"): self.verify(rows)


if __name__ == "__main__": unittest.main()
