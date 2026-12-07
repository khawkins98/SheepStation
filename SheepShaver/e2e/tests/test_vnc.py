import pytest

from sse2e import vnc as vnc_module
from sse2e.vnc import Vnc


class _Client:
    def __init__(self):
        self.calls = []

    def mouseMove(self, x, y):
        self.calls.append(("move", x, y))

    def mouseDown(self, button):
        self.calls.append(("down", button))

    def mouseDrag(self, x, y, *, step=1):
        self.calls.append(("drag", x, y, step))

    def mouseUp(self, button):
        self.calls.append(("up", button))

    def captureScreen(self, path):
        self.calls.append(("capture", path))


def test_vnc_calls_have_a_finite_transport_timeout(monkeypatch):
    seen = {}
    client = _Client()
    monkeypatch.setattr(
        vnc_module.api, "connect",
        lambda server, **kwargs: (seen.update(server=server, **kwargs) or client))

    vnc = Vnc(port=5903)

    assert vnc._client is client
    assert seen == {
        "server": "127.0.0.1::5903",
        "factory_class": vnc_module._VncFactory,
        "timeout": vnc_module.VNC_CALL_TIMEOUT,
    }
    assert 0 < vnc_module.VNC_CALL_TIMEOUT <= 30


def test_joined_frame_windows_cover_busy_host_full_frame_latency():
    assert vnc_module.VNC_CALL_TIMEOUT >= 30
    assert vnc_module.FRAME_RECEIPT_TIMEOUT >= vnc_module.VNC_CALL_TIMEOUT


def test_menu_select_holds_button_while_dragging_to_item():
    vnc = Vnc.__new__(Vnc)
    vnc._client = _Client()

    vnc.menu_select(230, 270, 120, settle=0)

    assert vnc._client.calls == [
        ("move", 230, 10),
        ("down", 1),
        ("drag", 270, 120, 6),
        ("up", 1),
    ]


def test_menu_select_caps_vncdotool_pause_count_below_transport_timeout():
    vnc = Vnc.__new__(Vnc)
    vnc._client = _Client()

    vnc.menu_select(10, 630, 470, menu_y=10, settle=0)

    _, _, _, step = vnc._client.calls[2]
    distance = 620
    pauses = (distance + step - 1) // step
    assert pauses <= vnc_module.MENU_DRAG_MAX_STEPS
    assert pauses * 0.2 < vnc_module.VNC_CALL_TIMEOUT


def test_open_menu_and_capture_screenshots_while_held_then_cancels():
    """The menu must be OPEN when captured, and must close WITHOUT selecting anything.

    Guessing menu item coordinates silently mis-selects, which is hard to distinguish from
    "the click did not register" -- so the discover step has to hold the menu open across
    the screenshot. And it must cancel by returning to the TITLE: releasing over an item
    would choose it.
    """
    vnc = Vnc.__new__(Vnc)
    vnc._client = _Client()

    vnc.open_menu_and_capture(246, "/tmp/menu.png", settle=0)

    assert vnc._client.calls == [
        ("move", 246, 10),
        ("down", 1),
        ("capture", "/tmp/menu.png"),   # captured while the button is still DOWN
        ("move", 246, 10),              # back to the title = cancel, not a selection
        ("up", 1),
    ]


def test_held_menu_review_keeps_same_press_through_capture_review_and_select():
    vnc = Vnc.__new__(Vnc)
    vnc._client = _Client()

    def review(path):
        assert path == "/tmp/held.png"
        assert vnc._client.calls[-1] == ("capture", path)
        assert ("up", 1) not in vnc._client.calls
        return (240, 90, 360, 110)

    selected = vnc.held_menu_review_select(
        220, 20, "/tmp/held.png", review, settle=0)

    assert selected == (240, 90, 360, 110)
    assert vnc._client.calls == [
        ("move", 220, 20),
        ("down", 1),
        ("capture", "/tmp/held.png"),
        ("drag", 300, 100, 4),
        ("up", 1),
    ]


def test_held_menu_review_cancels_and_releases_on_review_exception():
    vnc = Vnc.__new__(Vnc)
    vnc._client = _Client()

    def refuse(_path):
        raise TimeoutError("no reviewed response")

    try:
        vnc.held_menu_review_select(220, 20, "/tmp/held.png", refuse, settle=0)
    except TimeoutError:
        pass
    else:
        raise AssertionError("review exception was swallowed")

    assert vnc._client.calls == [
        ("move", 220, 20),
        ("down", 1),
        ("capture", "/tmp/held.png"),
        ("move", 220, 20),
        ("up", 1),
    ]


def test_held_menu_review_cleans_up_after_partial_mousedown_exception():
    class PartialDown(_Client):
        def mouseDown(self, button):
            super().mouseDown(button)
            raise OSError("reply lost after server consumed down")

    vnc = Vnc.__new__(Vnc)
    vnc._client = PartialDown()
    try:
        vnc.held_menu_review_select(220, 20, "/tmp/held.png", lambda _: (), settle=0)
    except OSError:
        pass
    else:
        raise AssertionError("partial mouseDown exception was swallowed")
    assert vnc._client.calls == [
        ("move", 220, 20),
        ("down", 1),
        ("move", 220, 20),
        ("up", 1),
    ]


def test_held_menu_review_surfaces_failed_release_after_review_refusal():
    class FailedRelease(_Client):
        def mouseUp(self, button):
            super().mouseUp(button)
            raise OSError("release transport lost")

    vnc = Vnc.__new__(Vnc)
    vnc._client = FailedRelease()

    def refuse(_path):
        raise TimeoutError("review refused")

    try:
        vnc.held_menu_review_select(220, 20, "/tmp/held.png", refuse, settle=0)
    except vnc_module.HeldMenuCleanupError as exc:
        assert "button state is unknown" in str(exc)
    else:
        raise AssertionError("cleanup transport failure was swallowed")
    assert vnc._client.calls[-2:] == [("move", 220, 20), ("up", 1)]


def test_submenu_select_enters_parent_row_horizontally_before_descending():
    vnc = Vnc.__new__(Vnc)
    vnc._client = _Client()

    vnc.submenu_select(285, 305, 215, 520, 264, settle=0)

    assert vnc._client.calls == [
        ("move", 285, 10),
        ("down", 1),
        ("drag", 305, 215, 11),
        ("drag", 520, 215, 11),  # enter Sharpen without crossing Sketch
        ("drag", 520, 264, 3),
        ("up", 1),
    ]


def test_click_when_converged_uses_a_long_settle_by_default():
    """Guards the DEFAULT, which is the whole point of this helper.

    On NewWorld the cursor converges through authentic relative ADB reports at a measured
    ~740 px/s ceiling (#416), so click()'s 0.2s default can press while the pointer is still
    in flight -- landing at an intermediate position while the cursor arrives correctly a
    moment later, which reads as "the click was ignored". If someone trims this default back,
    that failure returns silently, so pin it.
    """
    import inspect
    default = inspect.signature(Vnc.click_when_converged).parameters["settle"].default
    assert default >= 3.0

    # And it must actually delegate that settle to click(), not just declare it.
    vnc = Vnc.__new__(Vnc)
    seen = {}
    vnc.click = lambda x, y, settle=None: seen.update(x=x, y=y, settle=settle)
    vnc.click_when_converged(100, 200)
    assert seen == {"x": 100, "y": 200, "settle": default}


def test_held_click_preserves_down_state_for_polled_custom_controls(monkeypatch):
    vnc = Vnc.__new__(Vnc)
    vnc._client = _Client()
    sleeps = []
    monkeypatch.setattr("sse2e.vnc.time.sleep", sleeps.append)

    vnc.held_click(438, 210, settle=3.0, hold=0.35)

    assert vnc._client.calls == [
        ("move", 438, 210),
        ("down", 1),
        ("up", 1),
    ]
    assert sleeps == [3.0, 0.35]


def test_held_click_capture_brackets_frame_and_always_releases(monkeypatch):
    vnc = Vnc.__new__(Vnc)
    vnc._client = _Client()
    sleeps = []
    monkeypatch.setattr("sse2e.vnc.time.sleep", sleeps.append)

    vnc.held_click_capture(320, 400, "/tmp/pressed.png", settle=2.0, hold=0.5)

    assert vnc._client.calls == [
        ("move", 320, 400),
        ("down", 1),
        ("capture", "/tmp/pressed.png"),
        ("up", 1),
    ]
    assert sleeps == [2.0, 0.5]


def test_held_drag_converges_then_caps_transport_steps(monkeypatch):
    vnc = Vnc.__new__(Vnc)
    vnc._client = _Client()
    sleeps = []
    monkeypatch.setattr("sse2e.vnc.time.sleep", sleeps.append)

    vnc.held_drag(320, 354, 320, 260, settle=3.0, hold=0.35)

    assert vnc._client.calls == [
        ("move", 320, 354),
        ("down", 1),
        ("drag", 320, 260, 5),
        ("up", 1),
    ]
    assert sleeps == [3.0, 0.35, 0.35]


class _SizedClient(_Client):
    """Client whose RFB protocol reports a canvas size, as vncdotool's proxy does."""

    def __init__(self, width, height):
        super().__init__()
        self.protocol = type("P", (), {"width": width, "height": height})()

    def mousePress(self, button):
        self.calls.append(("press", button))


def _sized_vnc(monkeypatch, width, height):
    client = _SizedClient(width, height)
    monkeypatch.setattr(vnc_module.api, "connect", lambda server, **kwargs: client)
    return Vnc(port=5903), client


def test_guest_points_scale_to_a_larger_canvas_like_the_emulator(monkeypatch):
    # #2090: a 640x480 guest scaled into an 800x600 product canvas. The emulator maps
    # the canvas point back with map_display_axis (endpoints to endpoints), so the
    # forward mapping must hit the same guest pixel after the round trip.
    vnc, client = _sized_vnc(monkeypatch, 800, 600)
    vnc.set_guest_geometry(640, 480)
    vnc.click(414, 287, settle=0)
    vnc.pointer_move(0, 0)
    vnc.pointer_move(639, 479)
    assert client.calls[0] == ("move", 518, 359)
    assert client.calls[2:] == [("move", 0, 0), ("move", 799, 599)]
    back = vnc_module.map_display_axis(518, 800, 640), vnc_module.map_display_axis(359, 600, 480)
    assert back == (414, 287)


@pytest.mark.parametrize("rect", [
    (-30, 100, 10, 140),  # center is clipped on the left edge
    (630, 100, 670, 140),  # center is clipped on the right edge
    (100, -30, 140, 10),  # center is clipped on the top edge
    (100, 460, 140, 500),  # center is clipped on the bottom edge
])
def test_partially_clipped_control_center_is_rejected_not_clamped(monkeypatch, rect):
    vnc, client = _sized_vnc(monkeypatch, 800, 600)
    vnc.set_guest_geometry(640, 480)
    x = (rect[0] + rect[2]) // 2
    y = (rect[1] + rect[3]) // 2

    with pytest.raises(ValueError, match="outside 640x480 screen"):
        vnc.click(x, y, settle=0)

    # The prior clamping behavior would click the screen edge and could activate another item.
    assert client.calls == []


@pytest.mark.parametrize("operation", [
    pytest.param(lambda v: v.menu_select(10, 650, 200, menu_y=10, settle=0),
                 id="menu-select"),
    pytest.param(lambda v: v.open_menu_and_capture(650, "menu.png", menu_y=10, settle=0),
                 id="open-menu"),
    pytest.param(lambda v: v.open_submenu_and_capture(
        10, 650, 200, "submenu.png", menu_y=10, settle=0), id="open-submenu"),
    pytest.param(lambda v: v.submenu_select(
        10, 650, 100, 200, 200, menu_y=10, settle=0), id="submenu-waypoint"),
    pytest.param(lambda v: v.held_drag(10, 10, 650, 200, settle=0, hold=0),
                 id="held-drag"),
])
def test_composite_vnc_gestures_preflight_clipped_destinations(operation):
    vnc = Vnc.__new__(Vnc)
    vnc._client = _Client()
    vnc._guest_geometry = (640, 480)

    with pytest.raises(ValueError, match="outside 640x480 screen"):
        operation(vnc)

    # All destinations are known before the gesture starts, so rejection sends no move or down.
    assert vnc._client.calls == []


def test_reviewed_held_menu_target_outside_screen_cancels_and_releases():
    vnc = Vnc.__new__(Vnc)
    vnc._client = _Client()
    vnc._guest_geometry = (640, 480)

    with pytest.raises(ValueError, match="outside 640x480 screen"):
        vnc.held_menu_review_select(
            10, 10, "menu.png", lambda _path: (640, 100, 660, 120), settle=0,
        )

    assert vnc._client.calls == [
        ("move", 10, 10), ("down", 1), ("capture", "menu.png"),
        ("move", 10, 10), ("up", 1),
    ]


def test_guest_geometry_is_identity_when_the_guest_fills_the_canvas(monkeypatch):
    vnc, client = _sized_vnc(monkeypatch, 640, 480)
    vnc.set_guest_geometry(640, 480)
    vnc.pointer_move(414, 287)
    vnc.set_guest_geometry(None, None)
    vnc.pointer_move(414, 287)
    assert client.calls == [("move", 414, 287), ("move", 414, 287)]


def test_no_declared_geometry_keeps_the_historical_raw_coordinates(monkeypatch):
    vnc, client = _sized_vnc(monkeypatch, 800, 600)
    vnc.pointer_move(414, 287)
    assert client.calls == [("move", 414, 287)]
