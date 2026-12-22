import importlib.util
import tempfile
import unittest
from pathlib import Path


MODULE_PATH = Path(__file__).resolve().parents[1] / "diagnostics" / "ati-watch-select.py"
SPEC = importlib.util.spec_from_file_location("ati_watch_select", MODULE_PATH)
MODULE = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(MODULE)


class AtiWatchSelectorTest(unittest.TestCase):
    def test_corrupt_cells_decode_through_live_mode(self):
        mode = ("rage128", "xrgb8888", "82008000", "2560", "1", "640", "480")
        self.assertEqual(
            MODULE.points_from_mode(mode),
            [(340, 80), (350, 95), (350, 210), (341, 80)],
        )

    def test_pixel_points_are_published_atomically_at_run_barrier(self):
        with tempfile.TemporaryDirectory(dir="/tmp") as directory:
            root = Path(directory)
            run_dir = root / "ss-slots/slot2/runs/20260813-020000.1"
            run_dir.mkdir(parents=True)
            (run_dir / "boot.log").write_text(
                "[ATI-WATCH-MODE] adapter=rage128 pixel_format=xrgb8888 "
                "base=82008000 row_bytes=2560 mode_generation=1 size=640x480\n"
            )
            points = root / "points.txt"
            census = root / "census.log"
            census.write_text(
                f"launching -> {run_dir}/boot.log\n"
                "RAGE128PS_FINDER_PIXEL_POINTS_WAITING "
                f"screenshot={root / 'desktop.png'} points_file={points} timeout=120\n"
            )
            self.assertEqual(MODULE.publish_pixel_points(census), 0)
            self.assertEqual(
                points.read_text(), "340,80\n350,95\n350,210\n341,80\n"
            )
            self.assertFalse(points.with_suffix(".txt.part").exists())


if __name__ == "__main__":
    unittest.main()
