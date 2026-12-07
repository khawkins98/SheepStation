#!/usr/bin/env python3
"""Portable synthetic accumulator controls; no binding or guest-coverage evidence."""
import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
HEADER = ROOT / "SheepShaver/src/kpx_cpu/src/cpu/ppc/vm_execution_map.h"
FIXTURE = pathlib.Path(__file__).with_name("vm-execution-map-test.c")


class ExecutionMapTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tmp = tempfile.TemporaryDirectory()
        cls.binary = pathlib.Path(cls.tmp.name) / "map"
        cls.compile(cls.binary, HEADER)

    @classmethod
    def tearDownClass(cls):
        cls.tmp.cleanup()

    @staticmethod
    def compile(binary, header, cpp=False):
        subprocess.run((["c++", "-x", "c++", "-std=c++11"] if cpp else ["cc", "-std=c11"]) + [ "-Wall", "-Wextra", "-Werror", "-O1",
                        f'-DNS_EXEC_HEADER="{header}"', str(FIXTURE), "-o", str(binary)], check=True, timeout=120)

    def test_observation_controls(self):
        for case in ("early_late", "transitions", "witnesses", "completeness", "content", "caps", "clocks", "bounds"):
            with self.subTest(case=case):
                result = subprocess.run([str(self.binary), case], capture_output=True, text=True, timeout=30)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertIn("vm-execution-map: PASS", result.stdout)
                if case == "bounds":
                    print(result.stdout.strip())

    def test_cpp_consumer(self):
        binary = pathlib.Path(self.tmp.name) / "map-cpp"
        self.compile(binary, HEADER, cpp=True)
        result = subprocess.run([str(binary), "content"], capture_output=True, text=True, timeout=30)
        self.assertEqual(result.returncode, 0, result.stderr)

    def test_independent_mutations_are_rejected(self):
        source = HEADER.read_text()
        mutations = [
            ("repeat_erases_tail", "transitions", "if(!b->ntail || !ns_exec_key_equal(&key,&b->tail[(b->tail_next+NS_EXEC_TAIL-1)%NS_EXEC_TAIL].key))", "if(1)"),
            ("prefix_only", "early_late", "elapsed=now_ns-m->origin_ns;",
             "if(m->witness[lane]>4096) { return; }\n    elapsed=now_ns-m->origin_ns;"),
            ("content_alias", "content", "memcmp(a->words,b->words,sizeof(a->words))==0", "1"),
            ("missing_finish", "completeness", "m->started && m->finished && !m->overrun", "m->started && !m->overrun"),
        ]
        for name, case, old, new in mutations:
            with self.subTest(mutation=name):
                self.assertEqual(source.count(old), 1)
                header = pathlib.Path(self.tmp.name) / f"{name}.h"
                header.write_text(source.replace(old, new))
                binary = pathlib.Path(self.tmp.name) / name
                self.compile(binary, header)
                result = subprocess.run([str(binary), case], capture_output=True, text=True, timeout=30)
                self.assertNotEqual(result.returncode, 0, result.stdout)
                self.assertIn("Assertion", result.stderr)


if __name__ == "__main__":
    unittest.main()
