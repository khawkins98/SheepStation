import pytest

from sse2e import guards, system_alert, uidump
from sse2e.process_census import Process


@pytest.mark.parametrize("app,front,fresh,blocked", [
    ("Editor", 0, None, False),
    ("Finder", 0, None, True),
    (None, 0, None, True),
    ("Editor", -1, None, True),
    ("Editor", 0, "Editor", True),
    ("Editor", 0, "Finder", True),
])
def test_expected_dialog_requires_current_qualified_front(app, front, fresh, blocked):
    bounds = {"left": 0, "top": 0, "right": 100, "bottom": 80}
    snap = uidump.Snapshot({"frontWindowIndex": front, "windows": [
        {"index": 0, "title": "Save", "visible": True, "isDialog": True,
         "contentBounds": bounds, "structBounds": bounds},
    ]})
    if app:
        name = app.encode("mac_roman").hex()
        snap.foreground_process = Process((0, 7), name, "4150504c", "54455354",
                                          1, -1, 2, name)
    lines = ["[READY] desktop settled",
             "[APP] frontApp='Editor' modal=1 win=0x1 title='Save' ticks=5"]
    if fresh:
        lines.append(f"[APP] frontApp='{fresh}' modal=1 win=0x2 title='Save' ticks=6")
    ctx = guards.GuardContext(snapshot=snap, log_text="\n".join(lines), since_line=2)
    pipeline = guards.default_pipeline(expected_dialogs=(
        system_alert.Allowed("Editor", "Save", "requested save"),
    ))
    findings = pipeline.check(ctx)
    assert bool([f for f in findings if f.guard == "system_alert" and f.is_blocking]) == blocked
