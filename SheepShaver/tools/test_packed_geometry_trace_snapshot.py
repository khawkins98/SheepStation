#!/usr/bin/env python3
"""Pin #1685's coherent packed-geometry exit receipt contract.

The SIGTERM drain runs atexit handlers while the interpreter CPU can still
write this opt-in observer.  A scalar atomic load per counter is not a coherent
aggregate: parent and realm subsets could otherwise be from different accesses.
The receipt therefore acquires bounded writer exclusion or prints an explicit
non-measurement instead of an incoherent partial snapshot.
"""

import subprocess
import tempfile
import unittest
from pathlib import Path

from source_audit import SourceAuditCase, read_source


ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / "src/kpx_cpu/src/cpu/ppc/ppc-execute.cpp"
INCLUDE = ROOT / "src/include"


class PackedGeometryTraceSnapshotCase(SourceAuditCase):
    @classmethod
    def setUpClass(cls):
        cls.source = read_source(SOURCE, errors="replace")
        start = cls.source.index("static NsObserverSnapshotLock s_packed_geometry_trace_lock")
        cls.trace = cls.source[start:cls.source.index("static void ns_realm_split_print_row", start)]

    def test_report_uses_one_bounded_exclusive_snapshot(self):
        snapshot = self.trace[self.trace.index("static bool ns_packed_geometry_trace_snapshot"):
                              self.trace.index("static void ns_packed_geometry_trace_report")]
        self.assertIn("reader_lock_bounded(64)", snapshot)
        self.assertIn("s_packed_geometry_trace_lock.unlock();", snapshot)
        self.assertIn("return false;", snapshot)

    def test_unstable_live_cpu_is_named_not_rendered_as_counts(self):
        report = self.trace[self.trace.index("static void ns_packed_geometry_trace_report"):
                            self.trace.index("static inline void ns_packed_geometry_trace_note")]
        refusal = report.index("snapshot=UNMEASURED-LIVE-CPU")
        first_count = report.index("candidates=%llu")
        self.assertLess(refusal, first_count)
        self.assertIn("if (!ns_packed_geometry_trace_snapshot(&snapshot))", report[:first_count])
        self.assertIn("no counts printed", report[:first_count])

    def test_writer_exclusion_brackets_every_aggregate_mutation(self):
        note = self.trace[self.trace.index("static inline void ns_packed_geometry_trace_note"):]
        begin = note.index("s_packed_geometry_trace_lock.writer_lock();")
        end = note.index("s_packed_geometry_trace_lock.unlock();")
        self.assertLess(begin, note.index("++s_packed_geometry_candidates", begin))
        self.assertGreater(end, note.index("++s_packed_geometry_realms", begin))
        self.assertNotIn("__atomic_fetch_add(&s_packed_geometry_", note)

    def test_actual_lock_excludes_interleaved_writers_and_reader(self):
        """Compile the production lock and race four writers with one reader."""
        program = r'''
            #include <assert.h>
            #include <stdint.h>
            #include <thread>
            #include "ns_observer_snapshot_lock.h"
            struct Counts { uint64_t parent, subset, realm[2]; } counts = {};
            NsObserverSnapshotLock lock = { false };
            static void writer(unsigned id) {
                for (unsigned i = 0; i != 20000; ++i) {
                    lock.writer_lock();
                    ++counts.parent;
                    if ((i + id) & 1u) ++counts.subset;
                    ++counts.realm[(i + id) & 1u];
                    lock.unlock();
                }
            }
            int main() {
                std::thread writers[] = {std::thread(writer, 0), std::thread(writer, 1),
                                         std::thread(writer, 2), std::thread(writer, 3)};
                unsigned snapshots = 0;
                for (unsigned i = 0; i != 100000; ++i) {
                    if (!lock.reader_lock_bounded(64)) continue;
                    Counts snapshot = counts;
                    lock.unlock();
                    ++snapshots;
                    assert(snapshot.subset <= snapshot.parent);
                    assert(snapshot.realm[0] + snapshot.realm[1] == snapshot.parent);
                }
                assert(snapshots != 0);
                for (auto &writer : writers) writer.join();
                lock.writer_lock();
                Counts final_snapshot = counts;
                lock.unlock();
                assert(final_snapshot.parent == 80000);
                assert(final_snapshot.subset == 40000);
                assert(final_snapshot.realm[0] + final_snapshot.realm[1] == final_snapshot.parent);
            }
        '''
        with tempfile.TemporaryDirectory(prefix="ss-packed-lock-") as directory:
            source = Path(directory) / "lock.cpp"
            binary = Path(directory) / "lock"
            source.write_text(program, encoding="utf-8")
            compiled = subprocess.run(
                ["c++", "-std=c++11", "-pthread", "-I", str(INCLUDE), str(source),
                 "-o", str(binary)], capture_output=True, text=True, timeout=120)
            self.assertEqual(compiled.returncode, 0, compiled.stderr)
            run = subprocess.run([str(binary)], capture_output=True, text=True, timeout=20)
            self.assertEqual(run.returncode, 0, run.stderr)


if __name__ == "__main__":
    unittest.main()
