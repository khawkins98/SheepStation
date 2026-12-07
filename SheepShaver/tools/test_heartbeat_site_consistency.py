#!/usr/bin/env python3
"""Pin heartbeat engine guards to their matching ppc-cpu.cpp call sites."""

from pathlib import Path
import unittest

from source_audit import SourceAuditCase, read_source


SOURCE = (
    Path(__file__).resolve().parents[1]
    / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"
)
SOURCE = read_source(SOURCE, encoding="utf-8")


class HeartbeatSiteConsistencyTests(SourceAuditCase):
    def assert_guard_owns_tick(self, jit_mode: bool) -> None:
        mode = "true" if jit_mode else "false"
        guard = f"hb_engine_is_authoritative({mode},"
        tick = f"hb_tick(&hb, jit_log_file, {mode},"
        self.assertSourceCount(SOURCE, guard, 1)
        self.assertSourceCount(SOURCE, tick, 1)
        guard_at = SOURCE.index(guard)
        tick_at = SOURCE.index(tick)
        self.assertLess(guard_at, tick_at, f"{mode} guard must precede its heartbeat")
        # The guard and call are separated by the bounded NewWorld suffix formatter.
        # A wider gap means the check may have drifted to another periodic site—the
        # exact placement error that silenced JIT output in #722.
        self.assertLess(tick_at - guard_at, 6000, f"{mode} guard no longer owns its call")

    def test_jit_guard_owns_jit_heartbeat(self) -> None:
        self.assert_guard_owns_tick(True)

    def test_interpreter_guard_owns_interpreter_heartbeat(self) -> None:
        self.assert_guard_owns_tick(False)

    def test_quiet_decision_owns_both_periodic_sites(self) -> None:
        decision = "const bool heartbeat_enabled = jit_heartbeat_enabled();"
        guards = [
            "heartbeat_enabled && hb_engine_is_authoritative(true,",
            "heartbeat_enabled && hb_engine_is_authoritative(false,",
        ]
        self.assertSourceCount(SOURCE, decision, 2)
        self.assertSourceCount(SOURCE, "heartbeat_enabled && hb_engine_is_authoritative(", 2)
        decision_positions = [
            offset for offset in range(len(SOURCE)) if SOURCE.startswith(decision, offset)
        ]
        for guard in guards:
            self.assertSourceCount(SOURCE, guard, 1)
            guard_at = SOURCE.index(guard)
            owner_at = max(offset for offset in decision_positions if offset < guard_at)
            # Both sites have bounded periodic work between the cached decision and
            # their terminal heartbeat. A wider gap means the guard drifted away.
            self.assertLess(guard_at - owner_at, 12000)


if __name__ == "__main__":
    unittest.main()
