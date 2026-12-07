"""#2189: the workload launch converges on the volume window before typing the app name."""
from sse2e.scenario import front_window_title

# Lines as the emulator prints them (run4-ON of the 2026-09-29 AltiVec A/B, abridged).
LOG = (
    "[APP] frontApp='Finder' modal=0 win=0x10c08110 title='E2E Apps' ticks=1449\n"
    "[APP] frontApp='Folder Actions' modal=0 win=0x1f4e8300 title='????' ticks=1450\n"
    "[APP] frontApp='Finder' modal=0 win=0x10d1e910 title='Classilla 9.3.4b' ticks=1518\n"
)


def test_last_reported_front_window_wins():
    assert front_window_title(LOG) == "Classilla 9.3.4b"


def test_the_failure_is_distinguishable_from_the_volume():
    title = front_window_title(LOG)
    assert not title.startswith("E2E")
    assert front_window_title(LOG.splitlines(True)[0]).startswith("E2E")


def test_no_app_line_is_none_not_a_match():
    assert front_window_title("[BOOT] idle frontApp='Finder' modal=0 ticks=900 (15.0s)\n") is None
    assert front_window_title("") is None
