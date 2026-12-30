"""``SheepStation/tools/mcp_guest.py``: which Mac a call reaches, and how arguments are read (#343)."""
import json
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "SheepStation/tools"))

import mcp_guest


class McpGuestTests(unittest.TestCase):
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
