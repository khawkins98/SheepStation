#!/usr/bin/env python3
"""Offline unit tests for watchdog_stack_sampler.py (Spike 2 / G93-4)."""
from __future__ import annotations

import json
import struct
import sys
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
DIAG = TOOLS / "diagnostics"
E2E = TOOLS.parent / "e2e"
for _p in (str(TOOLS), str(DIAG), str(E2E)):
    if _p not in sys.path:
        sys.path.insert(0, _p)

import watchdog_stack_sampler as wss  # noqa: E402
from sse2e import rpc  # noqa: E402


def _make_ppc_func(name: str, code_words: int = 8) -> bytes:
    code = b"\x60\x00\x00\x00" * code_words
    tb_offset = len(code)
    out = bytearray(code)
    out += b"\x00\x00\x00\x00"
    out += bytes([0, 0, 0x20, 0x40, 0, 0, 0, 0])
    out += struct.pack(">I", tb_offset)
    raw = name.encode("ascii")
    out += struct.pack(">H", len(raw)) + raw
    while len(out) % 4:
        out += b"\x00"
    return bytes(out)


class WatchdogStackSamplerTests(unittest.TestCase):
    def test_parse_cpu_snapshot_captured_and_unavailable(self):
        gpr = [f"{0x01000000 + i:08x}" for i in range(32)]
        gpr[1] = "0080ff00"
        payload = json.dumps({
            "status": "CAPTURED",
            "request": 7,
            "depth": 1,
            "shadow": True,
            "pc": "00401014",
            "msr": "0000f030",  # EE=1, PR=1
            "lr": "00402020",
            "ctr": "00000010",
            "gpr": gpr,
            "primary_ticks": {"first": "00001234", "second": "00001234", "first_ok": True, "second_ok": True, "consistent": True},
            "emulator_ticks": {"first": "00001234", "second": "00001234", "first_ok": True, "second_ok": True, "consistent": True},
        })
        snap = wss.parse_cpu_snapshot_json(payload, 1.5)
        self.assertEqual(snap.status, "CAPTURED")
        self.assertEqual(snap.pc, 0x00401014)
        self.assertEqual(snap.sp, 0x0080FF00)
        self.assertTrue(snap.msr_ee)
        self.assertTrue(snap.msr_pr)
        self.assertEqual(snap.mode, "ppc_user")
        self.assertEqual(snap.pc_region, "ppc_ram_code")

        unavail = wss.parse_cpu_snapshot_json(
            json.dumps({"status": "UNAVAILABLE", "reason": "timeout", "request": 8}),
            251.2,
        )
        self.assertEqual(unavail.status, "UNAVAILABLE")
        self.assertEqual(unavail.reason, "timeout")
        self.assertEqual(unavail.mode, "unavailable")

    def test_walk_ppc_stack_symbolizes_and_stops_cleanly_at_mixed_mode(self):
        fn_leaf = _make_ppc_func("watchdog_ppc_spin", code_words=10)
        fn_caller = _make_ppc_func("probe_dispatch", code_words=12)
        fn_main = _make_ppc_func("main", code_words=12)
        code_base = 0x00401000
        code_blob = fn_leaf + fn_caller + fn_main
        pc = code_base + 0x10
        lr = code_base + len(fn_leaf) + 0x18
        main_lr = code_base + len(fn_leaf) + len(fn_caller) + 0x14

        sp0 = 0x00801000  # watchdog_ppc_spin frame
        sp1 = 0x00801040  # probe_dispatch frame
        sp2 = 0x00801080  # main frame
        sp_68k = 0x68001234  # Mixed Mode transition stops cleanly

        mem = bytearray(0x00810000)
        mem[code_base:code_base + len(code_blob)] = code_blob
        # PowerOpen ABI: [sp0+0]=sp1, [sp1+0]=sp2, [sp1+8]=main_lr, [sp2+0]=sp_68k, [sp2+8]=rom_lr
        struct.pack_into(">I", mem, sp0, sp1)
        struct.pack_into(">I", mem, sp1, sp2)
        struct.pack_into(">I", mem, sp1 + 8, main_lr)
        struct.pack_into(">I", mem, sp2, sp_68k)
        struct.pack_into(">I", mem, sp2 + 8, 0x50102030)

        def read_fn(addr: int, length: int) -> bytes:
            if addr < 0x1000 or addr + length > len(mem):
                raise rpc.RpcUnavailableError("unmapped")
            return bytes(mem[addr:addr + length])

        cpu = wss.CpuSnapshot(
            status="CAPTURED",
            reason=None,
            latency_ms=1.0,
            request=1,
            depth=1,
            shadow=True,
            pc=pc,
            msr=0x00007030,  # EE=0, PR=1
            lr=lr,
            ctr=0,
            sp=sp0,
            gpr=(0, sp0),
            primary_ticks=wss.TickViewSample(100, 100, True, True, True),
            emulator_ticks=wss.TickViewSample(100, 100, True, True, True),
            pc_region="ppc_ram_code",
            msr_ee=False,
            msr_pr=True,
            mode="ppc_user",
        )
        walk = wss.walk_ppc_stack(cpu, read_fn)
        self.assertEqual(walk.stop_reason, "mixed_mode_or_invalid_backchain")
        self.assertTrue(walk.uncertain)
        self.assertEqual(walk.frames[0].symbol, "watchdog_ppc_spin")
        self.assertEqual(walk.frames[0].offset, 0x10)
        self.assertEqual(walk.frames[1].symbol, "probe_dispatch")
        self.assertEqual(walk.frames[2].symbol, "main")
        self.assertEqual(walk.frames[3].region, "rom_toolbox")
        self.assertIsNone(walk.frames[3].symbol)

    def test_classify_episode_never_recommends_force_quit(self):
        def make_sample(
            t: float,
            *,
            status: str = "CAPTURED",
            pc: int = 0x00401010,
            msr: int = 0x0000F030,
            ticks: int = 100,
            hang: bool = False,
            modal: bool = False,
            menu: bool = False,
        ) -> wss.WatchdogSample:
            cpu = wss.CpuSnapshot(
                status=status,
                reason="timeout" if status != "CAPTURED" else None,
                latency_ms=1.2,
                request=1,
                depth=1,
                shadow=True,
                pc=pc if status == "CAPTURED" else None,
                msr=msr if status == "CAPTURED" else None,
                lr=0x00402000 if status == "CAPTURED" else None,
                ctr=0 if status == "CAPTURED" else None,
                sp=0x00801000 if status == "CAPTURED" else None,
                gpr=(),
                primary_ticks=wss.TickViewSample(ticks, ticks, True, True, True),
                emulator_ticks=wss.TickViewSample(ticks, ticks, True, True, True),
                pc_region=wss.classify_code_addr(pc) if status == "CAPTURED" else "unavailable",
                msr_ee=bool(msr & 0x8000) if status == "CAPTURED" else None,
                msr_pr=bool(msr & 0x4000) if status == "CAPTURED" else None,
                mode="ppc_user" if status == "CAPTURED" else "unavailable",
            )
            return wss.WatchdogSample(
                timestamp_s=t,
                cpu=cpu,
                stack=None,
                hang_state_active=hang,
                modal_awaiting_input=modal,
                modal_reason="test",
                menu_open=menu,
                ui_ticks=ticks,
                ui_foreground="WatchdogProbe",
                ui_snapshot_ok=True,
            )

        # Missing heartbeat with advancing ticks/PC -> healthy, never force quit.
        v_no_hb = wss.classify_episode(
            [make_sample(0.0, pc=0x401000, ticks=100), make_sample(1.0, pc=0x401020, ticks=160)],
            missing_heartbeat=True,
        )
        self.assertEqual(v_no_hb.classification, "HEALTHY_COMPUTE_MISSING_HEARTBEAT")
        self.assertFalse(v_no_hb.force_quit_recommended)

        # Modal awaiting input -> not a hang.
        v_modal = wss.classify_episode(
            [make_sample(0.0, modal=True, ticks=100), make_sample(1.0, modal=True, ticks=100)],
        )
        self.assertEqual(v_modal.classification, "MODAL_AWAITING_INPUT")
        self.assertFalse(v_modal.force_quit_recommended)

        # Single transient NanoKernel MSR[EE]=0 sample during menu tracking -> MENU_TRACKING, not STALLED_MASKED_DEC.
        nk_sample = make_sample(0.5, pc=0x00F230D8, msr=0x00001000, menu=True, ticks=100)
        v_menu = wss.classify_episode(
            [make_sample(0.0, menu=True, ticks=100), nk_sample],
        )
        self.assertEqual(v_menu.classification, "MENU_TRACKING")
        self.assertFalse(v_menu.force_quit_recommended)

        # Two sustained non-NanoKernel MSR[EE]=0 samples + HangState -> STALLED_MASKED_DEC, never auto-force-kills.
        v_ee0 = wss.classify_episode(
            [make_sample(0.0, msr=0x00007030, hang=True, ticks=100),
             make_sample(1.0, msr=0x00007030, hang=True, ticks=100)],
            hang_events=[{"event": "hang_state", "hanging": True}],
        )
        self.assertEqual(v_ee0.classification, "STALLED_MASKED_DEC")
        self.assertFalse(v_ee0.force_quit_recommended)

        # NanoKernel PwrIdle (MSR[POW]=1, MSR[EE]=1) -> NANOKERNEL_IDLE_OR_WAIT.
        nk_idle = make_sample(0.0, pc=0x00F19DF4, msr=0x00049002, ticks=100)
        nk_idle2 = make_sample(1.0, pc=0x00F19DF4, msr=0x00049002, ticks=160)
        v_idle = wss.classify_episode([nk_idle, nk_idle2])
        self.assertEqual(v_idle.classification, "NANOKERNEL_IDLE_OR_WAIT")
        self.assertFalse(v_idle.force_quit_recommended)

        # Frozen PC in 68k DR arena -> SUSPECTED_68K_DR_SPIN, uncertain=True, never force quit.
        dr_pin1 = make_sample(0.0, pc=0x680B07F0, msr=0x0000D032, ticks=100)
        dr_pin2 = make_sample(1.0, pc=0x680B07F0, msr=0x0000D032, ticks=160)
        v_dr_pin = wss.classify_episode([dr_pin1, dr_pin2])
        self.assertEqual(v_dr_pin.classification, "SUSPECTED_68K_DR_SPIN")
        self.assertTrue(v_dr_pin.uncertain)
        self.assertFalse(v_dr_pin.force_quit_recommended)

        # DR timeout -> CPU_UNSERVICED_OR_DR_SPIN, uncertain=True, never force quit.
        v_dr = wss.classify_episode(
            [make_sample(0.0, status="UNAVAILABLE"), make_sample(1.0, status="UNAVAILABLE")],
        )
        self.assertEqual(v_dr.classification, "CPU_UNSERVICED_OR_DR_SPIN")
        self.assertTrue(v_dr.uncertain)
        self.assertFalse(v_dr.force_quit_recommended)


if __name__ == "__main__":
    unittest.main()
