"""``SheepStation/tools/mcp_guest.py``: which Mac a call reaches, how arguments are read, and what a
start passes to the emulator (#343)."""
import contextlib
import io
import json
import os
import socket
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "SheepStation/tools"))

import mcp_guest

# Runs the launch command as mcp-headless does, with the arguments --nvram-bundle adds.
SERVER = """#!{python}
import json, subprocess, sys
args = sys.argv[1:]
launch = [v for k, v in zip(args, args[1:]) if k in ("--launch", "--launch-arg")]
if "--nvram-bundle" in args:
    launch += ["--nvram-store-dir", args[args.index("--nvram-bundle") + 1] + "/nvram-state"]
subprocess.run(launch)
print(json.dumps({{"token": "t"}}), flush=True)
sys.stdin.read()
"""
SHEEP = """#!{python}
import json, os, sys
json.dump(sys.argv[1:], open(os.environ["SS_RUN"] + "/args.json", "w"))
print("sheep: no such profile")
sys.exit(1)
"""


@contextlib.contextmanager
def stub_programs():
    with tempfile.TemporaryDirectory(prefix="mcp guest ") as tmp:
        paths = {}
        for name, text in (("SERVER", SERVER), ("SHEEP", SHEEP), ("BRIDGE", "#!/bin/sh\n")):
            paths[name] = Path(tmp).resolve() / name.lower()
            paths[name].write_text(text.format(python=sys.executable))
            paths[name].chmod(0o755)
        with mock.patch.multiple(mcp_guest, **paths):
            yield Path(tmp).resolve()


def emulator_args(work: Path, **options) -> list[str]:
    """What the emulator itself is given."""
    (work / "run").mkdir()
    server = mcp_guest.start_server(work / "run", "label", 60, **options)
    server.stdout.readline()
    mcp_guest.stop_server(server)
    server.stdout.close()
    return json.loads((work / "run/args.json").read_text())


class McpGuestTests(unittest.TestCase):
    def test_nothing_is_shared_forwarded_or_saved_unless_asked(self):
        # run_mcp_live_922.py starts its Mac this way.
        with stub_programs() as tmp:
            args = emulator_args(tmp)
        self.assertIn("NS_NVRAM_NATIVE_WIRE=0", args)
        self.assertEqual(args[-5:], ["--", "--fastappletalk", "false", "--noclipboard", "true"])

    def test_a_folder_a_port_and_saved_settings_reach_the_emulator(self):
        with stub_programs() as tmp:
            share = tmp / "a 'b\" $HOME; `x` *\u00e4"
            share.mkdir()
            args = emulator_args(tmp, nvram=True, share=mcp_guest.folder(str(share)), forward=8123)
        self.assertIn("NS_NVRAM_NATIVE_WIRE=1", args)
        self.assertEqual(args[args.index("true") + 1:], [
            "--extfs", str(share), "--redir", "tcp:8123:10.0.2.15:8123",
            "--nvram-store-dir", f"{tmp}/run/nvram/nvram-state"])

    def test_a_share_must_be_a_folder_and_a_port_free(self):
        with self.assertRaises(mcp_guest.argparse.ArgumentTypeError):
            mcp_guest.folder(__file__)
        with socket.socket() as taken:
            taken.bind(("127.0.0.1", 0))
            taken.listen()
            port = str(taken.getsockname()[1])
            with self.assertRaisesRegex(mcp_guest.argparse.ArgumentTypeError, "cannot use port"):
                mcp_guest.free_port(port)
        self.assertEqual(mcp_guest.free_port(port), int(port))
        for text in ("0", "65536", "80:80", "-1", ""):
            with self.assertRaisesRegex(mcp_guest.argparse.ArgumentTypeError, "not a port"):
                mcp_guest.free_port(text)

    def test_a_mac_that_never_comes_up_leaves_the_end_of_its_log(self):
        session = types.SimpleNamespace(clone_disk=lambda *_: None, apply_su_schedule=lambda *_: None)
        out = io.StringIO()
        with stub_programs() as tmp, contextlib.redirect_stdout(out), \
                mock.patch.object(mcp_guest.tempfile, "tempdir", str(tmp)), \
                mock.patch.object(mcp_guest.signal, "signal"), \
                mock.patch.dict(sys.modules, {"sse2e": types.SimpleNamespace(session=session)}):
            mcp_guest.main(["start", "--system", "unused.dsk"])
            self.assertEqual(list(tmp.glob(mcp_guest.PREFIX + "*")), [], "its files must be gone")
        self.assertIn("--- end of launch.log\nsheep: no such profile\n", out.getvalue())

    def test_the_files_go_even_if_the_terminal_has_gone(self):
        session = types.SimpleNamespace(clone_disk=lambda *_: None, apply_su_schedule=lambda *_: None)
        with stub_programs() as tmp, \
                mock.patch.object(mcp_guest, "print_log_ends", side_effect=BrokenPipeError), \
                mock.patch.object(mcp_guest.tempfile, "tempdir", str(tmp)), \
                mock.patch.object(mcp_guest.signal, "signal"), \
                mock.patch.dict(sys.modules, {"sse2e": types.SimpleNamespace(session=session)}):
            with self.assertRaises(BrokenPipeError), contextlib.redirect_stdout(io.StringIO()):
                mcp_guest.main(["start", "--system", "unused.dsk"])
            self.assertEqual(list(tmp.glob(mcp_guest.PREFIX + "*")), [])

    def test_the_tool_list_shows_types_values_and_what_is_required(self):
        self.assertEqual(mcp_guest.parameters({
            "properties": {
                "vm_id": {"type": "string"},
                "mode": {"type": "string", "enum": ["plain", "foreground"], "default": "plain"},
                "steps": {"type": "array", "items": {"properties": {"x": {"type": "integer", "minimum": 0}},
                                                     "required": ["x"]}},
                "timeout_ms": {"type": "integer", "minimum": 0, "maximum": 30000},
                "title": {"type": "string"},
                "verify": {"type": "boolean", "default": False},
            },
            "required": ["vm_id", "title"],
        }), 'title: string, [mode: plain|foreground = "plain"], [steps: [{x: integer 0..}]], '
            "[timeout_ms: integer 0..30000], [verify: boolean = false]")

    def test_a_call_reaches_only_this_checkouts_live_mac(self):
        with tempfile.TemporaryDirectory() as tmp, \
                mock.patch.object(mcp_guest.tempfile, "gettempdir", return_value=tmp):
            def add(name, repo, pid):
                work = Path(tmp) / (mcp_guest.PREFIX + name)
                work.mkdir()
                (work / "session.json").write_text(json.dumps({"repo": repo, "pid": pid}))
                return work.resolve()

            ours = str(mcp_guest.REPO)
            add("other-checkout", "/elsewhere", os.getpid())
            with mock.patch.object(mcp_guest, "alive", side_effect=lambda pid: pid == os.getpid()):
                add("dead", ours, 1)
                with self.assertRaisesRegex(SystemExit, "no Mac"):
                    mcp_guest.current()
                mine = add("mine", ours, os.getpid())
                self.assertEqual(mcp_guest.current()[0], mine)
                add("second", ours, os.getpid())
                with self.assertRaisesRegex(SystemExit, "2 Mac"):
                    mcp_guest.current()

    def test_arguments(self):
        for text, expected in (("x=10", ("x", 10)), ("verify=true", ("verify", True)),
                               ("title=Save", ("title", "Save")), ('text="10"', ("text", "10")),
                               ("text=a=b", ("text", "a=b"))):
            self.assertEqual(mcp_guest.argument(text), expected)
        with self.assertRaises(mcp_guest.argparse.ArgumentTypeError):
            mcp_guest.argument("Save")


if __name__ == "__main__":
    unittest.main()
