"""Offline Hosted OpenGL frame, drawable identity and lifecycle controls."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SHEEPSHAVER = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(SHEEPSHAVER / "e2e"))
from host_opengl_journal import check_journal  # noqa: E402


GRID = (
    "grid frame=0 draws=1100 cells=256 bad=0 error=0",
    "grid frame=1 draws=1100 cells=256 bad=0 error=0",
)
PAIR = (
    "pair frame=0 port=0 rgb=ffff,0000,0000",
    "pair frame=0 port=1 rgb=0000,ffff,0000",
    "pair frame=1 port=0 rgb=0000,0000,ffff",
    "pair frame=1 port=1 rgb=ffff,ffff,0000",
)


def journal(lines):
    return "\n".join((
        "app-entry", "entry-word=5058fcf8", "getmemfragment=0", "findsymbol=0",
        "guest-query=2048",
        "triangle-metadata=pass agl=1.1 gpu=1 memory=33554432 depth=16 stencil=0 strings=1 lights=8",
        *lines, "triangle=pass", "closeconnection=0", "app-exit",
    ))


class HostedOpenGLTests(unittest.TestCase):
    def test_passing_frames(self):
        check_journal(journal(GRID), grid=True)
        check_journal(journal(PAIR), window_pair=True)

    def test_frame_order_and_lifecycle(self):
        for mode, lines in (("grid", GRID), ("window_pair", PAIR)):
            for bad in (lines[:-1], lines[::-1], lines + lines, GRID + PAIR):
                with self.subTest(mode=mode, records=bad), self.assertRaises(RuntimeError):
                    check_journal(journal(bad), **{mode: True})
            for token in ("app-entry", "triangle=pass", "closeconnection=0", "app-exit"):
                with self.subTest(mode=mode, missing=token), self.assertRaises(RuntimeError):
                    check_journal(journal(lines).replace(token, ""), **{mode: True})

    def test_conflicting_lifecycle(self):
        for mode, lines in (("grid", GRID), ("window_pair", PAIR),
                            ("front_buffer", ("front-finish=pass",))):
            clean = journal(lines)
            for extra in ("lights=4", "getmemfragment=-50", "closeconnection=-50",
                          "triangle=pass", "app-exit\napp-entry", "guest-query=-1"):
                with self.subTest(mode=mode, extra=extra), self.assertRaises(RuntimeError):
                    check_journal(journal((*lines, extra)), **{mode: True})
            for key, bad in (("findsymbol=0", "findsymbol=-50"), ("guest-query=2048", "guest-query=-1"),
                             ("lights=8", "lights=4"), ("gpu=1", "gpu=0"),
                             ("getmemfragment=0", "getmemfragment=-50")):
                with self.subTest(mode=mode, key=key), self.assertRaises(RuntimeError):
                    check_journal(clean.replace(key, bad), **{mode: True})

    def test_grid_corruption(self):
        for key, changed in (("bad=0", "bad=1"), ("error=0", "error=501"),
                             ("cells=256", "cells=255"), ("draws=1100", "draws=1099"),
                             ("frame=1", "frame=0")):
            with self.subTest(key=key), self.assertRaises(RuntimeError):
                check_journal(journal(GRID).replace(key, changed, 1), grid=True)

    def test_pair_colors_follow_frame_and_window(self):
        # Preserve the frame and port labels, so metadata alone still matches.
        for sources in ((1, 0, 3, 2), (0, 1, 0, 1), (0, 1, 3, 3)):
            records = [PAIR[i].split("rgb=")[0] + "rgb=" + PAIR[j].split("rgb=")[1]
                       for i, j in enumerate(sources)]
            with self.subTest(sources=sources), self.assertRaises(RuntimeError):
                check_journal(journal(records), window_pair=True)

    def test_original_probes(self):
        check_journal(journal(["front-finish=pass"]), front_buffer=True)
        textured = ["glu-table=pass indexed-lighting=pass sequential-lighting=pass",
                    "texture-inputs=cross-page gl-error=0 buffer-rect=pass"]
        textured.extend(f"matrix-roundtrip mode={mode} result=pass"
                        for mode in ("1700", "1701", "1702"))
        check_journal(journal(textured))
        for extra in ("gl-error=501", "matrix-roundtrip mode=1700 result=pass", "lights=4"):
            with self.subTest(extra=extra), self.assertRaises(RuntimeError):
                check_journal(journal([*textured, extra]))
        with self.assertRaises(RuntimeError):
            check_journal(journal(textured[:-1]))

    def test_grid_oracle(self):
        source = SHEEPSHAVER / "tools" / "guest-testbench" / "grid_oracle_test.c"
        with tempfile.TemporaryDirectory() as work:
            exe = Path(work) / "grid-oracle"
            subprocess.run(["cc", "-std=c99", "-Wall", "-Wextra", "-Werror",
                            str(source), "-o", str(exe)], check=True, timeout=30)
            subprocess.run([str(exe)], check=True, timeout=10)


if __name__ == "__main__":
    unittest.main()
