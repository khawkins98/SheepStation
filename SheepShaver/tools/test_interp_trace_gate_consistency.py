"""Pin the interpreter decode-trace / trace-DB dispatch contract.

The quiescent path may skip the non-inline block-range scan only when decode
tracing is off.  The store trace DB is an independent armer of the shared
per-instruction path, and both observers must run before the guest opcode.
"""

import re
import unittest
from pathlib import Path

from source_audit import SourceAuditCase, read_source


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-cpu.cpp"


class InterpTraceGateConsistencyCase(SourceAuditCase):
    @classmethod
    def setUpClass(cls):
        cls.source = read_source(SOURCE, errors="replace")
        start = cls.source.index("void powerpc_cpu::execute(uint32 entry)")
        cls.execute = cls.source[start:]

    def test_quiescent_path_short_circuits_block_range_scan(self):
        gate = re.compile(
            r"\(ns_dtrace_enabled\(\)\s*&&\s*"
            r"dtrace_block_has_target\(bi->pc, bi->size\)\)\s*"
            r"\|\|\s*store_tracedb_armed\(\)"
        )
        self.assertEqual(len(gate.findall(self.execute)), 1)

    def test_decode_trace_and_store_db_share_the_pre_execute_path(self):
        gate = self.execute.index("(ns_dtrace_enabled() && dtrace_block_has_target")
        slow_end = self.execute.index("} else {", gate)
        slow = self.execute[gate:slow_end]
        probe = slow.index("dtrace_probe_instr(ipc);")
        tracedb = slow.index("store_tracedb_observe(regs_ptr(), ipc, bi->di[k].opcode);")
        execute = slow.index("bi->di[k].execute(this, bi->di[k].opcode);")
        self.assertLess(probe, tracedb)
        self.assertLess(tracedb, execute)

    def test_decode_gate_is_cached_and_eagerly_initialized(self):
        wrapper = self.requireRegex(
            r"static inline bool ns_dtrace_enabled\(void\) \{(?P<body>.*?)\n\}",
            self.source,
            re.DOTALL,
        )
        self.assertIn("static const bool on = dtrace_init();", wrapper.group("body"))
        self.assertIn("(void)ns_dtrace_enabled();", self.execute)

    def test_store_db_covers_uncached_postpublication_interpreter(self):
        self.assertIn("(void)store_tracedb_armed();", self.execute)
        uncached = self.execute.index(
            "store_tracedb_observe(regs_ptr(), (uint32)pc(), opcode);"
        )
        execute = self.execute.index("ii->execute(this, opcode);", uncached)
        self.assertLess(uncached, execute)


if __name__ == "__main__":
    unittest.main()
