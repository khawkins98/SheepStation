#!/usr/bin/env python3
"""Source contract for the fail-closed Finder Command-W observer."""
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = (ROOT / "src/Unix/ati_pm4_runtime.cpp").read_text()
EMUL = (ROOT / "src/emul_op.cpp").read_text()
HEADER = (ROOT / "src/include/main.h").read_text()


def require(text: str, needle: str) -> None:
    if needle not in text:
        raise AssertionError(f"missing APP-observer contract: {needle}")


for needle in (
    "ati_repaint_last_finder_title",
    'if (!strcmp(app, "Finder"))',
    "background Control Strip",
    "ati_repaint_command_w_complete_start >",
    "ati_repaint_last_finder_action",
    "ati_repaint_command_w_complete_end <= action",
	"const bool finder_state_changed",
	"if (finder_state_changed)",
	"Repeated Finder samples are scheduler observations",
    'detail == 0x37u',
    'detail == 0x0du',
    'prior-window=%08x current-window=%08x',
    'prior-ticks=%u current-ticks=%u',
):
    require(MAIN, needle)

signature = ("NSATIRepaintLedgerMarkAppState(const char *app, const char *title,\n"
             "\tuint32 window, uint32 ticks)")
require(MAIN, signature)
require(HEADER, signature)
require(EMUL, "NSATIRepaintLedgerMarkAppState(app, title, front, ticks)")


def finder_sample(state: dict[str, int | str], title: str, window: int,
                  action: int, ticks: int) -> None:
    """Mirror the distinct Finder title/window anchor update."""
    if title != state["title"] or window != state["window"]:
        state.update(title=title, window=window, action=action, ticks=ticks)


# A scheduler sample between W-down and W-up must not move the Sacrifice anchor
# inside the chord. A real title/window transition still advances it.
finder = {"title": "Sacrifice", "window": 0x1120FE30,
          "action": 22, "ticks": 14000}
finder_sample(finder, "Sacrifice", 0x1120FE30, 31, 14533)
assert finder["action"] == 22 and finder["ticks"] == 14000
chord_start, chord_end, desktop_action = 30, 33, 34
assert chord_start > finder["action"] and chord_end <= desktop_action
finder_sample(finder, "Desktop", 0x10AE6F80, desktop_action, 14593)
assert finder == {"title": "Desktop", "window": 0x10AE6F80,
                  "action": 34, "ticks": 14593}

print("PASS: ATI repaint APP observer requires a Finder-only complete Command-W edge")
