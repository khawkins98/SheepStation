"""Actual guest-source host controls and prepared-byte parsers; never a guest run."""
from pathlib import Path
import importlib.util
import os
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "tools/experimental/wp4-program-stimulus"


def module(name):
    spec = importlib.util.spec_from_file_location("wp4_stimulus_" + name, SOURCE / (name + ".py"))
    result = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(result)
    return result


receipt, artifact = module("receipt"), module("artifact")
NONCE, BUILD = "0123456789abcdef", "0123456789abcdef"


class ActualSourceControls(unittest.TestCase):
    def compile_run(self, mutation=None):
        with tempfile.TemporaryDirectory() as directory:
            target = Path(directory)
            for filename in ("program_stimulus.c", "protocol.h"):
                text = (SOURCE / "guest" / filename).read_text()
                if mutation and mutation[0] == filename:
                    self.assertEqual(text.count(mutation[1]), 1)
                    text = text.replace(mutation[1], mutation[2])
                (target / filename).write_text(text)
            for filename in ("host_mac.h", "control.c"):
                shutil.copyfile(SOURCE / "host" / filename, target / filename)
            command = [os.environ.get("CC", "cc"), "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror",
                       "-Wno-multichar", "-I", str(target), str(target / "control.c"), "-o", str(target / "control")]
            built = subprocess.run(command, capture_output=True, text=True, timeout=60)
            self.assertEqual(built.returncode, 0, built.stderr)
            ran = subprocess.run([str(target / "control")], capture_output=True, text=True, timeout=10)
            if mutation:
                self.assertNotEqual(ran.returncode, 0, ran.stdout)
                self.assertIn("Assertion", ran.stderr)
            else:
                self.assertEqual(ran.returncode, 0, ran.stderr)
            return ran.stdout

    def test_actual_application_ordering_parser_and_formatter(self):
        text = self.compile_run()
        self.assertIn("guest execution/PR/exception response UNMEASURED", text)
        before = [line for line in text.splitlines() if line.startswith("WP4BEFORE")]
        after = [line for line in text.splitlines() if line.startswith("WP4AFTER")]
        self.assertEqual(len(before), 3)
        self.assertEqual(len(after), 3)
        for mode, start, end in zip(receipt.MODES, before, after):
            parsed = receipt.parse_before((start + "\r").encode(), NONCE, mode, BUILD)
            self.assertEqual(parsed["pc"], parsed["entry"] + 12)
            self.assertEqual(receipt.parse_after((end + "\r").encode(), NONCE, mode, BUILD)["returned"], 0x6a17)

    def test_load_bearing_application_mutants(self):
        mutants = [
            ("protocol.h", "parsed.low = low;", "parsed.low = low ^ 1u;"),
            ("protocol.h", "parsed.mode = (enum WP4Mode)i;", "parsed.mode = WP4_BENIGN;"),
            ("program_stimulus.c", "return closed;", "(void)closed; return noErr;"),
            ("program_stimulus.c", 'if (err != noErr) return failure(&app, "before-flush", err);', "(void)err;"),
            ("program_stimulus.c", "if (err != noErr || closed != noErr)", "if (err != noErr)"),
            ("program_stimulus.c", 'if (err != fnfErr) return failure(&app, "stale-after", err);', "(void)err;"),
            ("program_stimulus.c", "if (!stub || !stub_identity(parsed.mode, stub, &identity))",
             "if (!stub || (stub_identity(parsed.mode, stub, &identity), 0))"),
            ("program_stimulus.c", "err = write_new(&app, before_name, receipt);",
             "result = stub(parsed.high, parsed.low); err = write_new(&app, before_name, receipt);"),
        ]
        for mutant in mutants:
            with self.subTest(mutant=mutant):
                self.compile_run(mutant)


class ReceiptControls(unittest.TestCase):
    def setUp(self):
        self.before = ("WP4BEFOREv1 nonce=" + NONCE + " mode=privileged build=" + BUILD +
                       " descriptor=00200018 toc=00300000 entry=00100030 pc=0010003c word=7ce000a6"
                       " hi=01234567 lo=89abcdef words=7c651b78,7c862378,38e06a17,7ce000a6,7ce33b78,4e800020\r").encode()
        self.after = f"WP4AFTERv1 nonce={NONCE} mode=privileged build={BUILD} returned=0000d032\r".encode()

    def test_refuse_mismatched_or_partial_file_evidence(self):
        for old, new in [(b"pc=0010003c", b"pc=00100040"), (b"word=7ce000a6", b"word=00000000"),
                         (b"lo=89abcdef", b"lo=89abcdee"), (b"7c651b78,", b"7c651b79,"),
                         (b"descriptor=00200018", b"descriptor=00200019")]:
            with self.subTest(change=(old, new)), self.assertRaises(ValueError):
                receipt.parse_before(self.before.replace(old, new), NONCE, "privileged", BUILD)
        for data in [self.before[:-1], self.before + b"x", self.before + self.before,
                     self.before.replace(b" mode=", b"\x00mode="), self.before.replace(b" mode=", b"  mode=")]:
            with self.subTest(data=data), self.assertRaises(ValueError):
                receipt.parse_before(data, NONCE, "privileged", BUILD)
        for nonce, mode, build in [("fedcba9876543210", "privileged", BUILD), (NONCE, "illegal", BUILD),
                                   (NONCE, "privileged", "fedcba9876543210")]:
            with self.subTest(nonce=nonce, mode=mode, build=build), self.assertRaises(ValueError):
                receipt.parse_before(self.before, nonce, mode, build)

    def test_after_preserves_response_without_imposing_bare_metal_result(self):
        self.assertEqual(receipt.parse_after(self.after, NONCE, "privileged", BUILD)["returned"], 0xd032)
        with self.assertRaises(ValueError):
            receipt.parse_after(self.after + b"\r", NONCE, "privileged", BUILD)
        with self.assertRaises(ValueError):
            receipt.parse_after(self.after, NONCE, "illegal", BUILD)

    def test_input_cli_is_fresh_and_refuses_invalid_contract(self):
        for nonce, mode in [("0000000000000000", "benign"), ("ABCDEF0123456789", "benign"), (NONCE, "trap")]:
            with self.subTest(nonce=nonce, mode=mode), self.assertRaises(ValueError):
                receipt.render_input(nonce, mode)
        for mode in receipt.MODES:
            self.assertEqual(receipt.render_input(NONCE, mode), f"WP4INPUTv1 nonce={NONCE} mode={mode}\r".encode())
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "input"
            command = [os.sys.executable, str(SOURCE / "receipt.py"), "--nonce", NONCE, "--mode", "benign", "--output", str(path)]
            self.assertEqual(subprocess.run(command, capture_output=True, timeout=120).returncode, 0)
            first = path.read_bytes()
            self.assertNotEqual(subprocess.run(command, capture_output=True, timeout=120).returncode, 0)
            self.assertEqual(path.read_bytes(), first)
            dangling = Path(directory) / "dangling"
            missing = Path(directory) / "missing"
            dangling.symlink_to(missing)
            self.assertNotEqual(subprocess.run(command[:-1] + [str(dangling)], capture_output=True, timeout=120).returncode, 0)
            self.assertFalse(missing.exists())

    def test_builder_refuses_existing_or_dangling_output_without_docker(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            preserved = root / "preserved"
            preserved.mkdir()
            (preserved / "marker").write_text("retained")
            dangling = root / "dangling"
            dangling.symlink_to(root / "not-created")
            for path in (preserved, dangling):
                run = subprocess.run([os.sys.executable, str(SOURCE / "build.py"), "--output", str(path)],
                                     capture_output=True, text=True, timeout=120)
                self.assertNotEqual(run.returncode, 0)
                self.assertIn("output must not exist", run.stderr)
            self.assertEqual((preserved / "marker").read_text(), "retained")
            self.assertFalse((root / "not-created").exists())


def resource_fork(size, include_cfrg=True):
    resources = [(b"SIZE", -1, size)] + ([(b"cfrg", 0, b"synthetic-cfrg")] if include_cfrg else [])
    body, types, refs = bytearray(), bytearray(), bytearray()
    type_length = 2 + len(resources) * 8
    for kind, identity, value in resources:
        types += kind + struct.pack(">HH", 0, type_length + len(refs))
        refs += struct.pack(">hh", identity, -1) + b"\0" + len(body).to_bytes(3, "big") + bytes(4)
        body += struct.pack(">I", len(value)) + value
    table = bytearray(28)
    table[24:28] = struct.pack(">HH", 28, 28 + type_length + len(refs))
    table += struct.pack(">H", len(resources) - 1) + types + refs
    header = struct.pack(">IIII", 256, 256 + len(body), len(body), len(table))
    return header + bytes(256 - 16) + body + table


def package(code=None, size=None, include_cfrg=True):
    if code is None:
        code = b"".join(struct.pack(">6I", *words) for words in artifact.WORDS.values())
    pef = bytearray(68)
    pef[:12] = b"Joy!peffpwpc"
    pef[32:34] = struct.pack(">H", 1)
    struct.pack_into(">IIII", pef, 48, len(code), len(code), len(code), 68)
    pef += code
    rsrc = resource_fork(size or struct.pack(">HII", 0x80, 2 << 20, 1 << 20), include_cfrg)
    header = bytearray(128)
    header[1:17] = bytes([15]) + b"WP4ProgramProbe"
    header[65:73] = b"APPLWP4P"
    struct.pack_into(">II", header, 83, len(pef), len(rsrc))
    return header + pef + bytes((-len(pef)) % 128) + rsrc


class ArtifactControls(unittest.TestCase):
    def test_only_exact_aligned_machine_words_and_resource_identity_admit(self):
        good = package()
        self.assertEqual(artifact.inspect(good)["creator"], "WP4P")
        code = b"".join(struct.pack(">6I", *words) for words in artifact.WORDS.values())
        cases = [good[:65] + b"TEXT" + good[69:], good[:-1],
                 package(code=code.replace(bytes.fromhex("7ce000a6"), bytes.fromhex("7cc000a6"))),
                 package(code=code + struct.pack(">6I", *artifact.WORDS["benign"])),
                 package(code=b"x" + code), package(include_cfrg=False),
                 package(size=struct.pack(">HII", 0x80, 1 << 20, 1 << 20)),
                 package(size=struct.pack(">HII", 0, 2 << 20, 1 << 20))]
        for data in cases:
            with self.subTest(data=data[:16]), self.assertRaises(ValueError):
                artifact.inspect(data)


if __name__ == "__main__":
    unittest.main()
