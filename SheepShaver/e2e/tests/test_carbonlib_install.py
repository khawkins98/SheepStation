from types import SimpleNamespace

import run_carbonlib_install as installer


def test_installer_refuses_stale_or_unrelated_panels():
    panel = SimpleNamespace(visible=True, active=True, suspect=False, collapsed=False,
                            _d={"ptr": "0x00001234"})
    snap = SimpleNamespace(front_window=lambda: panel)
    line = "[APP] frontApp='Apple SW Install' modal=1 win=0x1234 title='License' ticks=77\n"
    owners = {"Apple SW Install"}
    assert installer._owned_panel(snap, line, 0, owners) is panel
    assert installer._owned_panel(snap, line, 1, owners) is None
    assert installer._owned_panel(snap, line + line.replace("Apple SW Install", "Finder"), 0, owners) is None
    assert installer._owned_panel(snap, line.replace("1234", "abcd"), 0, owners) is None


def test_installer_requires_exact_live_button():
    button = SimpleNamespace(type="button", enabled=True, actionable=True, text="Don't Agree")
    panel = SimpleNamespace(items=[button])
    assert installer._find_button(panel, ["Agree"]) is None
    button.text = "Agree"
    assert installer._find_button(panel, ["Agree"]) is button
    button.actionable = False
    assert installer._find_button(panel, ["Agree"]) is None
