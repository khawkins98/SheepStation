"""Host-only replay of the #3127 Finder/Control Strip observations."""

import json
from types import SimpleNamespace

import pytest

import run_apps_922 as apps
import run_photoshop_smoke as smoke
from run_newworld import LifecycleLeaseGuard
from sse2e import vm_policy
from test_photoshop_private_navigation import snapshot


TARGET = "Applications (Mac OS 9)"


def finder(ticks, title=TARGET, ptr="0x13a2630", modal=False):
    return f"[APP] frontApp='Finder' modal={int(modal)} win={ptr} title='{title}' ticks={ticks}\n"


def strip(ticks, title="9", ptr="0xeca85d0"):
    return f"[APP] frontApp='Control Strip Extension' modal=0 win={ptr} title='{title}' ticks={ticks}\n"


# Ordered APP records from the #3116 f1e sampler-on archive around UIDUMP 1-0.
PARENT = finder(5011, "untitled", "0x1331f10")
POST_OPEN = finder(5021) + strip(5038) + "".join(
    finder(tick) + strip(tick + 1) for tick in (5067, 5097, 5127, 5157, 5187))
AFTER_UIDUMP = finder(5217) + strip(5218)

# The one-shot lifecycle retained a legacy capture at 4522 and a rolling
# foreground-v1 Finder receipt at 5498, both at this window pointer.
LIVE_WINDOW = "0x01333650"
LIVE_PARENT = "0x013335a0"
LIVE_OPEN = (finder(4328, ptr=LIVE_WINDOW) + finder(4508, ptr=LIVE_WINDOW)
             + strip(4529, "", "0xeca8660"))
LIVE_LATE = (finder(5468, ptr=LIVE_WINDOW) + strip(5491, "", "0xeca8660")
             + finder(5498, ptr=LIVE_WINDOW) + strip(5521, "", "0xeca8660"))

# #3127 cda177c installed startup, separate from the earlier Open failures.
STARTUP_NONCE = "4319f17f"
STARTUP_WINDOW = "0x988520"
STARTUP_BEFORE = strip(8559, "", "0xeca8650") + finder(8565, ptr=STARTUP_WINDOW)
STARTUP_CONFLICT = strip(8589, "", "0xeca8650")
STARTUP_AFTER = finder(8598, ptr=STARTUP_WINDOW)


def reply(title, ticks, ptr, *, qualified=False, modal=False, nonce=None, owner="Finder"):
    snap = snapshot(title, nonce=nonce or f"reply-{ticks}", ticks=ticks, finder=False,
                    qualified=qualified, owner=owner)
    snap.front_window()._d["ptr"] = ptr
    snap.raw["modalActive"] = snap.modal_active = modal
    return snap


@pytest.mark.parametrize("bad_event", [
    finder(5187, modal=True),
    finder(5187, "System Folder", "0x111"),
    "[APP] frontApp='SimpleText' modal=0 win=0x111 title='9' ticks=5187\n",
])
def test_extension_does_not_hide_an_intervening_owner_or_window(bad_event):
    snap = reply("9", 5210, "0x0eca85d0")
    history = POST_OPEN.replace(finder(5187), bad_event)
    events = [smoke.observe.parse_app(line) for line in history.splitlines()]
    assert smoke._finder_opened(events, snap, TARGET) is None


def test_open_can_use_a_current_finder_window_without_control_strip():
    snap = reply(TARGET, 5022, "0x013a2630")
    event = smoke.observe.parse_app(finder(5021))
    assert smoke._finder_opened([event], snap, TARGET) == event


@pytest.mark.parametrize("mode", ["archived", "stale", "stale-during-verify", "partial-at-return",
                                  "stale-with-replacement-parent",
                                  "qualified", "ordinary", "modal", "wrong-window",
                                  "changed-after-reply", "changed-after-selection", "veto-then-fresh"])
def test_open_replay_requires_new_authority_before_simpletext(mode, monkeypatch, tmp_path):
    now = [0.0]
    keys = []
    requests = []
    log = [PARENT]
    stale_at_start = mode in ("stale", "stale-with-replacement-parent")
    stale = stale_at_start or mode == "stale-during-verify"
    injected_during_verify = False
    if stale_at_start:
        log.append(POST_OPEN)

    def log_text():
        return "".join(log)

    def action_with_log(callback):
        nonlocal injected_during_verify
        if not injected_during_verify and keys == ["Applications"] and mode in (
                "stale-during-verify", "veto-then-fresh"):
            log.append(POST_OPEN if mode == "stale-during-verify" else strip(5015))
            injected_during_verify = True
        return callback(log_text())

    def fresh(_path, *, timeout, poll):
        requests.append(smoke.uidump._foreground_requests.get())
        if "super-o" not in keys:
            ticks = (5210 if stale_at_start else 5012) + len(requests)
            return reply("Desktop", ticks, "0xaff8c0", qualified=True)
        if not requests[-1]:
            return reply("9", 5210, "0x0eca85d0")
        if mode in ("archived", "partial-at-return"):
            return reply("9", 5220, "0x0eca85d0")
        if mode == "stale-with-replacement-parent":
            return reply("Desktop", 5220, "0xaff8c1", qualified=True)
        if stale:
            return reply("9", 5220, "0x0eca85d0")
        if mode == "changed-after-reply" or (mode == "changed-after-selection" and keys[-1] == "SimpleText"):
            log.append(finder(5230, modal=True) + finder(5231))
        return reply(TARGET, 5220, "0x111" if mode == "wrong-window" else "0x013a2630",
                     qualified=mode != "ordinary", modal=mode == "modal")

    def key(value):
        keys.append(value)
        if mode == "partial-at-return":
            # A read at the return boundary can end partway through a write.
            log.append(finder(5187).removesuffix("\n"))

    def sleep(delay):
        now[0] += delay
        if delay == 3.0 and keys == ["Applications", "super-o"]:
            if mode == "partial-at-return":
                log.append("\n" + strip(5188))
            elif not stale:
                log.append(POST_OPEN + AFTER_UIDUMP)

    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", sleep)
    monkeypatch.setattr(smoke.uidump, "_snapshot", fresh)
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda **_: None, log_text=log_text,
                             action_with_log=action_with_log)
    vnc = SimpleNamespace(key=key, type_text=lambda text, **_: keys.append(text),
                          capture=lambda _: None)
    if stale:
        with pytest.raises(RuntimeError, match="fresh actionable Finder receipt required for 'Desktop'"):
            smoke._open_finder_path(runner, vnc, tmp_path, (TARGET,), qualified_navigation=True)
        assert injected_during_verify == (mode == "stale-during-verify")
        assert requests.count(False) == (0 if mode == "stale-during-verify" else 1)
    else:
        folder = smoke._open_finder_path(runner, vnc, tmp_path, (TARGET,), qualified_navigation=True)
        assert folder == (TARGET, 0x13A2630)
        if mode in ("qualified", "veto-then-fresh"):
            smoke._open_app_from_finder(runner, vnc, folder, "SimpleText", delay=1.0)
            assert keys == ["Applications", "super-o", "SimpleText", "super-o"]
        else:
            with pytest.raises(RuntimeError, match="fresh actionable Finder receipt required"):
                smoke._open_app_from_finder(runner, vnc, folder, "SimpleText", delay=1.0)
    if mode == "stale-during-verify":
        assert keys == ["Applications"]
    elif mode not in ("qualified", "veto-then-fresh"):
        assert keys == ["Applications", "super-o"] + (
            ["SimpleText"] if mode == "changed-after-selection" else [])
    if mode == "veto-then-fresh":
        assert injected_during_verify and requests[:4] == [True] * 4
    assert any(requests)


@pytest.mark.parametrize(("change", "after_selection"), [
    ("modal", False), ("extension", False), ("modal", True), ("extension", True),
    ("replacement-desktop", True),
])
def test_first_component_requires_actionable_desktop_before_each_input(
        change, after_selection, monkeypatch, tmp_path):
    now = [0.0]
    keys = []
    requests = 0

    def fresh(_path, *, timeout, poll):
        nonlocal requests
        requests += 1
        ticks = 3911 + requests
        if requests == 1 or (after_selection and not keys):
            return reply("Desktop", ticks, "0xafb230", qualified=True)
        if change == "modal":
            return reply("Desktop", ticks, "0xafb230", qualified=True, modal=True)
        if change == "extension":
            return reply("9", ticks, "0x0eca85d0")
        return reply("Desktop", ticks, "0xafb232", qualified=True)

    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))
    monkeypatch.setattr(smoke.uidump, "_snapshot", fresh)
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda **_: None, log_text=lambda: "",
                             action_with_log=lambda callback: callback(""))
    vnc = SimpleNamespace(key=keys.append, type_text=lambda text, **_: keys.append(text))
    with pytest.raises(RuntimeError, match="fresh actionable Finder receipt required for 'Desktop'"):
        smoke._open_finder_path(runner, vnc, tmp_path, ("untitled", TARGET),
                                qualified_navigation=True)
    assert keys == (["untitled"] if after_selection else [])


@pytest.mark.parametrize("phase,prior_keys", [
    ("folder-type", []), ("folder-open", ["Applications"]),
    ("app-type", []), ("app-open", ["SimpleText"]), ("startup-close", []),
])
@pytest.mark.parametrize("event", ["app-conflict", "expired"])
def test_finder_input_veto_rechecks_at_guarded_dispatch(
        phase, prior_keys, event, monkeypatch, tmp_path):
    now = [0.0]
    keys = []
    boot_log = tmp_path / "boot.log"
    boot_log.touch()
    injected = False
    action_checks = None
    startup = phase == "startup-close"
    folder = phase.startswith("folder")
    title = "AppleWorks 6" if startup else "Desktop" if folder else TARGET
    pointer = "0xafb230" if folder else LIVE_WINDOW

    class Guard(LifecycleLeaseGuard):
        def verify(self, *, require_live=True):
            nonlocal action_checks, injected
            if action_checks is None:
                return
            action_checks += 1
            if keys == prior_keys and action_checks == 1 and not injected:
                if event == "expired":
                    now[0] += 61.0 if startup else 5.0
                else:
                    with boot_log.open("a") as stream:
                        stream.write(finder(101, "Desktop", "0xafb230") if startup
                                     else finder(101, title, pointer, modal=True))
                injected = True

        def action(self, callback):
            nonlocal action_checks
            assert action_checks is None
            action_checks = 0
            try:
                return super().action(callback)
            finally:
                action_checks = None

    requests = 0

    def fresh(_path, *, timeout, poll):
        nonlocal requests
        requests += 1
        if startup and injected:
            return reply("Desktop", 102, "0xafb230", qualified=True)
        return reply(title, 100, pointer, qualified=True, nonce=f"request-{requests}")

    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))
    monkeypatch.setattr(smoke.uidump, "_snapshot", fresh)
    runner = smoke.SlotRunner(tmp_path / "system.dsk", tmp_path, 3)
    runner.run_dir = tmp_path
    runner.proc = SimpleNamespace(poll=lambda: None)
    runner.guard = Guard(None, 0, 0, tmp_path, "test")
    client = runner.guarded_client(SimpleNamespace(
        key=keys.append, type_text=lambda name, **_: keys.append(name)))
    if startup:
        if event == "expired":
            with pytest.raises(RuntimeError, match="did not settle to Desktop within 60s"):
                smoke._settle_qualified_finder_desktop(runner, client, tmp_path)
        else:
            smoke._settle_qualified_finder_desktop(runner, client, tmp_path)
        receipt = json.loads((tmp_path / "startup-close.json").read_text())
        first = receipt["samples"][0]
        assert first["decision"] == ("final-window-refused" if event == "app-conflict"
                                     else "final-deadline-expired")
        if event == "app-conflict":
            assert first["final_guard"]["first_conflicting_app_row"] == (
                finder(101, "Desktop", "0xafb230").rstrip())
        assert first["dispatch"] == "not-attempted"
    else:
        with pytest.raises(RuntimeError, match="fresh actionable Finder receipt required"):
            if folder:
                smoke._open_finder_path(runner, client, tmp_path, (TARGET,), qualified_navigation=True)
            else:
                smoke._open_app_from_finder(runner, client, (TARGET, int(pointer, 16)),
                                            "SimpleText", delay=1.0)
    assert injected
    assert keys == prior_keys


@pytest.mark.parametrize("mode", [
    "send", "outside-before-desktop", "send-then-timeout", "finder-after-strip", "strip-at-final",
    "partial-at-final", "final-expired", "lease-before-read",
    "lease-after-key", "key-error",
])
def test_startup_close_receipt_replays_archived_prefixes(mode, monkeypatch, tmp_path):
    now = [0.0]
    reads, keys = [], []
    requests = 0
    path = tmp_path / "startup-close.json"
    final = STARTUP_BEFORE
    if mode in ("strip-at-final", "finder-after-strip"):
        final += STARTUP_CONFLICT
    if mode == "finder-after-strip":
        final += STARTUP_AFTER
    if mode == "partial-at-final":
        final += STARTUP_CONFLICT[:-1]

    def fresh(_path, *, timeout, poll):
        nonlocal requests
        requests += 1
        if requests == 1:
            return reply(TARGET, 8585, STARTUP_WINDOW, qualified=True, nonce=STARTUP_NONCE)
        if mode in ("send", "outside-before-desktop"):
            if requests == 2:
                if mode == "outside-before-desktop":
                    return reply("System Folder", 8600, "0x4477", qualified=True)
                return reply(TARGET, 8600, STARTUP_WINDOW, qualified=True)
            return reply("Desktop", 8601, "0xafb230", qualified=True)
        now[0] += timeout
        raise TimeoutError("no matching reply")

    def guarded_log():
        reads.append("final")
        if mode == "final-expired":
            now[0] = 60.0
        return final

    def action(callback):
        if mode == "lease-before-read":
            raise smoke.LifecycleLeaseError("lost lease before read")
        value = callback(guarded_log())
        if mode == "lease-after-key":
            raise smoke.LifecycleLeaseError("lost lease after key")
        return value

    def key(value):
        # The receipt must never be persisted before the existing guard and key.
        assert not path.exists()
        keys.append(value)
        if mode == "key-error":
            raise OSError("key call failed")

    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))
    monkeypatch.setattr(smoke.uidump, "_snapshot", fresh)
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda: None, log_text=lambda: final,
                             action_with_log=action)
    client = SimpleNamespace(key=key)
    if mode in ("send", "outside-before-desktop"):
        smoke._open_finder_path(runner, client, tmp_path, (), qualified_navigation=True)
    elif mode.startswith("lease-"):
        with pytest.raises(smoke.LifecycleLeaseError, match="lost lease"):
            smoke._open_finder_path(runner, client, tmp_path, (), qualified_navigation=True)
    elif mode == "key-error":
        with pytest.raises(OSError, match="key call failed"):
            smoke._open_finder_path(runner, client, tmp_path, (), qualified_navigation=True)
    else:
        with pytest.raises(RuntimeError, match="did not settle to Desktop within 60s"):
            smoke._open_finder_path(runner, client, tmp_path, (), qualified_navigation=True)

    receipt = json.loads(path.read_text())
    first = receipt["samples"][0]
    assert first["nonce"] == STARTUP_NONCE
    assert first["ticks"] == 8585
    assert first["window"] == {"title": TARGET, "ptr": STARTUP_WINDOW, "window_class": "document"}
    assert first["precheck"]["app_checked"] is False
    assert receipt["guest_key_delivery"] == "UNMEASURED"
    assert receipt["omitted_samples"] == 0
    called = mode in ("send", "outside-before-desktop", "send-then-timeout", "lease-after-key",
                      "key-error")
    assert keys == (["super-w"] if called else [])
    assert first["dispatch"] == ("key-call-entered" if mode == "key-error"
                                else "key-call-returned" if called else "not-attempted")
    decisions = {
        "send": "close-dispatched", "outside-before-desktop": "close-dispatched",
        "send-then-timeout": "close-dispatched",
        "finder-after-strip": "final-window-refused", "strip-at-final": "final-window-refused",
        "partial-at-final": "final-window-refused",
        "final-expired": "final-deadline-expired", "lease-before-read": "guarded-action-interrupted",
        "lease-after-key": "guarded-action-interrupted", "key-error": "guarded-action-interrupted",
    }
    assert first["decision"] == decisions[mode]
    assert first["precheck"]["reason"] is None
    if mode == "lease-before-read":
        assert reads == []
        assert first["final_guard"] is None
    else:
        assert reads[0] == "final"
        assert first["final_guard"]["end_chars"] == len(final)
        conflict = (STARTUP_CONFLICT.rstrip() if mode in ("strip-at-final", "finder-after-strip")
                    else None)
        assert first["final_guard"]["first_conflicting_app_row"] == conflict
    if mode == "partial-at-final":
        assert first["final_guard"]["reason"] == "pending-app-row"
        assert first["final_guard"]["pending_app_fragment"] == STARTUP_CONFLICT.rstrip()
    if mode == "send":
        assert receipt["outcome"] == "desktop-observed"
        assert receipt["samples"][1]["decision"] == "close-already-sent"
        assert receipt["samples"][1]["final_guard"] is None
        assert first["next_actionable_window"]["ticks"] == 8600
        assert first["first_actionable_window_change"]["window"]["title"] == "Desktop"
    elif mode == "outside-before-desktop":
        assert receipt["outcome"] == "desktop-observed"
        assert receipt["samples"][1]["decision"] == "window-outside-close-policy"
        assert receipt["samples"][1]["precheck"]["app_checked"]
        assert first["next_actionable_window"]["window"]["title"] == "System Folder"
        assert first["first_actionable_window_change"] == first["next_actionable_window"]
    elif mode.startswith("lease-") or mode == "key-error":
        assert receipt["outcome"] == "interrupted"
    else:
        assert receipt["outcome"] == "settle-timeout"
        if mode == "send-then-timeout":
            assert first["next_actionable_window"] is None
            assert first["first_actionable_window_change"] is None
        if mode != "final-expired":
            last = receipt["samples"][-1]
            assert last["decision"] == "snapshot-timeout"
            assert all(last[key] is None for key in ("nonce", "ticks", "window", "precheck", "final_guard"))


def test_startup_close_receipt_bounds_foreground_refusals_and_timeouts(monkeypatch, tmp_path):
    now = [0.0]
    requests = 0

    def fresh(_path, *, timeout, poll):
        nonlocal requests
        requests += 1
        if requests == 1:
            raise smoke.uidump.ForegroundBudgetExpired("expired", {"ticks": 8500})
        if requests == 2:
            raise smoke.CensusUnmeasured("foreground identity mismatch")
        # Fast failed reads exercise the receipt cap without changing the settle bound.
        now[0] += min(timeout, 0.1)
        raise TimeoutError("no matching reply")

    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))
    monkeypatch.setattr(smoke.uidump, "_snapshot", fresh)
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda: None)
    with pytest.raises(RuntimeError, match="did not settle to Desktop within 60s"):
        smoke._settle_qualified_finder_desktop(runner, None, tmp_path)

    receipt = json.loads((tmp_path / "startup-close.json").read_text())
    samples = receipt["samples"]
    assert len(samples) == 320
    assert receipt["omitted_samples"] == requests - len(samples) > 0
    assert samples[0]["decision"] == "foreground-budget-expired"
    assert samples[0]["nonce"] == "expired" and samples[0]["ticks"] == 8500
    assert samples[1]["decision"] == "foreground-refused"
    assert samples[1]["detail"] == "foreground identity mismatch"
    assert all(s["precheck"] is None and s["final_guard"] is None for s in samples)
    assert all(s["dispatch"] == "not-attempted" for s in samples)


@pytest.mark.parametrize("mode", [
    "no-app", "late-strip", "retry-target", "retry-parent", "stale-ticks", "stale-nonce",
    "unqualified", "wrong-owner", "wrong-title", "wrong-parent", "modal",
    "invalid-pointer", "inactive", "hidden", "suspect", "dialog",
    "newer-modal", "newer-window", "newer-path", "lease-change", "parent-retitled",
    "pre-existing-window", "old-replaced-pointer", "unrelated-pointer", "competing-pointer",
    "target-then-parent", "same-tick-then-parent", "same-tick-only",
    "candidate-retitled", "candidate-modal", "candidate-extension-modal",
])
def test_current_target_or_exact_retry_parent(mode, monkeypatch, tmp_path):
    now = [0.0]
    keys = []
    requests = []
    lease_changed = False
    target_served = False
    before_ticks = None
    later = {
        "newer-modal": finder(5501, ptr=LIVE_WINDOW, modal=True),
        "newer-window": finder(5501, ptr="0x111"),
        "newer-path": finder(5501, "System Folder", LIVE_WINDOW),
    }.get(mode, "")
    log = [finder(4400, ptr=LIVE_WINDOW)] if mode == "old-replaced-pointer" else []

    def key(value):
        keys.append(value)
        if mode == "retry-parent" and keys.count("super-o") == 2:
            log.append(finder(5590, ptr=LIVE_WINDOW))
        elif mode == "parent-retitled":
            log.append(finder(4508, ptr="0xaff8c0"))
        elif mode in ("same-tick-then-parent", "same-tick-only"):
            # Cmd-O and the resulting APP row can share the pre-command
            # UIDUMP tick. The row is beyond the byte boundary either way.
            log.append(finder(before_ticks, ptr=LIVE_WINDOW))
        elif mode not in ("no-app", "retry-parent"):
            # These rows arrive after dispatch but before key() returns.
            log.append(finder(4508, ptr=LIVE_WINDOW) + strip(4529, "", "0xeca8660") + later)
            if mode == "competing-pointer":
                log.append(finder(4530, ptr="0x111") + finder(4531, ptr=LIVE_WINDOW))
            elif mode in ("candidate-retitled", "candidate-modal"):
                modal = mode == "candidate-modal"
                log.append(finder(4530, "" if modal else "System Folder", LIVE_WINDOW, modal=modal)
                           + finder(4531, ptr=LIVE_WINDOW))
            elif mode == "candidate-extension-modal":
                log.append(f"[APP] frontApp='Control Strip Extension' modal=1 win={LIVE_WINDOW} "
                           "title='Alert' ticks=4530\n" + finder(4531, ptr=LIVE_WINDOW))

    def verify(**_):
        if lease_changed:
            raise smoke.LifecycleLeaseError("lease replaced during log read")

    def log_text():
        nonlocal lease_changed
        if target_served and mode == "lease-change":
            lease_changed = True
        return "".join(log)

    def fresh(_path, *, timeout, poll):
        nonlocal before_ticks, target_served
        foreground = smoke.uidump._foreground_requests.get()
        assert smoke.uidump._snapshot_lease.get() == runner.verify
        requests.append(foreground)
        opens = keys.count("super-o")
        if not opens:
            before_ticks = 4500 + len(requests)
            snap = reply("Desktop", before_ticks, "0xaff8c0", qualified=True)
            if mode == "pre-existing-window":
                snap.windows.append(reply(TARGET, 4500, "0x111").front_window())
            return snap
        if not foreground:
            return reply(TARGET, 4522, LIVE_WINDOW)
        if mode in ("retry-target", "retry-parent") and opens == 1 and now[0] < 15:
            now[0] += timeout
            raise TimeoutError("confirmation request expired")
        if mode == "retry-parent" and opens == 1:
            return reply("Desktop", 5498 + len(requests), "0xaff8c0", qualified=True)
        if mode in ("target-then-parent", "same-tick-then-parent"):
            return reply("Desktop", 5498, "0xaff8c0", qualified=True)
        if mode == "wrong-parent":
            return reply("Desktop", 5498, "0xaff8c1", qualified=True)
        if mode in ("late-strip", "retry-target") and not target_served:
            log.append(LIVE_LATE)
        target_served = True
        snap = reply("System Folder" if mode == "wrong-title" else TARGET,
                     4502 if mode == "stale-ticks" else 5498,
                     {"invalid-pointer": "0x0", "parent-retitled": "0xaff8c0",
                      "unrelated-pointer": "0x111"}.get(mode, LIVE_WINDOW),
                     nonce=("reply-4503" if mode == "stale-nonce" else f"new-{len(requests)}"),
                     qualified=mode != "unqualified", modal=mode == "modal",
                     owner="SimpleText" if mode == "wrong-owner" else "Finder")
        front = snap.front_window()
        if mode == "inactive":
            front.active = False
        if mode == "hidden":
            front.visible = False
        if mode == "suspect":
            front.suspect = True
        if mode == "dialog":
            snap.front_window_is_dialog_record = True
        if mode == "retry-parent":
            # A genuinely new target after the second Open follows the new
            # before-command receipt in both nonce and guest time.
            return reply(TARGET, 5598, LIVE_WINDOW, qualified=True)
        return snap

    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))
    monkeypatch.setattr(smoke.uidump, "_snapshot", fresh)
    runner = SimpleNamespace(dump_dir=tmp_path, verify=verify, log_text=log_text,
                             action_with_log=lambda callback: callback(log_text()))
    vnc = SimpleNamespace(key=key, type_text=lambda name, **_: keys.append(name),
                          capture=lambda _: None)
    if mode in ("late-strip", "retry-target", "retry-parent"):
        folder = smoke._open_finder_path(runner, vnc, tmp_path, (TARGET,),
                                         qualified_navigation=True)
        assert folder == (TARGET, 0x1333650)
        saved, = tmp_path.glob("*-foreground.json")
        assert json.loads(saved.read_text())["ticks"] == (5598 if mode == "retry-parent" else 5498)
        if mode in ("late-strip", "retry-target"):
            with pytest.raises(RuntimeError, match="fresh actionable Finder receipt required"):
                smoke._open_app_from_finder(runner, vnc, folder, "SimpleText", delay=1.0)
    elif mode == "lease-change":
        with pytest.raises(smoke.LifecycleLeaseError, match="lease replaced during log read"):
            smoke._open_finder_path(runner, vnc, tmp_path, (TARGET,), qualified_navigation=True)
        assert not list(tmp_path.glob("*-foreground.json"))
    else:
        with pytest.raises(RuntimeError, match="fresh actionable Finder receipt required for 'Desktop'"):
            smoke._open_finder_path(runner, vnc, tmp_path, (TARGET,), qualified_navigation=True)
        assert not list(tmp_path.glob("*-foreground.json"))
    assert keys == ["Applications", "super-o"] * (2 if mode == "retry-parent" else 1)


@pytest.mark.parametrize("live", [False, True])
def test_simpletext_replays_startup_handoff_and_both_folder_opens(
        live, monkeypatch, tmp_path):
    class AppActive(Exception):
        pass

    now = [0.0]
    actions = []
    receipts = []
    log = ["[READY]\n"]
    # Startup APP events from the f1e sampler-on archive. Qualified replies
    # at those windows are synthetic positive controls for the new guard.
    startup_rows = [
        ("AppleWorks 6", 3473, "0x988210", True, finder(3473, "AppleWorks 6", "0x988210")),
        (TARGET, 3806, "0x9884f0", True, finder(3806, TARGET, "0x9884f0")),
        ("", 3880, "0x0eca85d0", False, strip(3880, "")),
        ("untitled", 3897, "0x12ef070", True, finder(3897, "untitled", "0x12ef070")),
        ("Desktop", 3911, "0xafb230", True, finder(3911, "Desktop", "0xafb230")),
    ]
    if live:
        startup_rows = [
            ("AppleWorks 6", 3343, "0x988210", True, finder(3343, "AppleWorks 6", "0x988210")),
            (TARGET, 3471, "0x9884f0", True, finder(3471, TARGET, "0x9884f0")),
            ("", 3494, "0x0eca8660", False, strip(3494, "", "0xeca8660")),
            ("untitled", 3564, "0x101d870", True, finder(3564, "untitled", "0x101d870")),
            ("Desktop", 3572, "0xafb230", True, finder(3572, "Desktop", "0xafb230")),
        ]
    startup = iter(startup_rows)
    volume = finder(4166, "untitled", "0x1331f10") + strip(4168, "") + "".join(
        finder(tick, "untitled", "0x1331f10") + strip(tick + 1, "")
        for tick in (4227, 4257, 4287, 4317, 4347))
    if live:
        volume = (finder(3867, "untitled", LIVE_PARENT) + strip(3869, "", "0xeca8660")
                  + finder(4020, "untitled", LIVE_PARENT))

    runner = smoke.SlotRunner(tmp_path / "private-system.dsk", tmp_path, 3,
                              profile="newworld-native-product-v0228",
                              extra_env={"NS_UI_AUTH": "1", "NS_UI_FOREGROUND_SNAPSHOT": "1",
                                         "NS_NM_TRACE": "1", **vm_policy.PIN_HYBRID_ENV})
    runner.run_dir = tmp_path
    runner.proc = SimpleNamespace(poll=lambda: None)

    def read_text(path, *, require_live):
        assert path == tmp_path / "boot.log"
        return "".join(log)

    runner.guard = SimpleNamespace(read_text=read_text, verify=lambda **_: None,
                                   action_with_log=lambda path, callback:
                                   callback(read_text(path, require_live=True)),
                                   action=lambda callback: callback())

    def fresh(_path, *, timeout, poll):
        foreground = smoke.uidump._foreground_requests.get()
        assert smoke.uidump._snapshot_lease.get() == runner.verify
        index = len(receipts)
        row = next(startup, None)
        if row is not None:
            title, ticks, ptr, qualified, event = row
            log.append(event)
        else:
            opens = actions.count("super-o")
            if not foreground:
                if live:
                    title, ticks, ptr = ((TARGET, 4522, LIVE_WINDOW) if opens == 2
                                         else ("untitled", 4056, LIVE_PARENT))
                else:
                    title, ticks = ("", 4349) if opens == 1 else ("9", 5210)
                    ptr = "0x0eca85d0"
                qualified = False
            else:
                title, base_ticks, ptr = [
                    ("Desktop", 3572 if live else 3911, "0xafb230"),
                    ("untitled", 4310 if live else 4900, LIVE_PARENT if live else "0x1331f10"),
                    (TARGET, 5487 if live else 5240, LIVE_WINDOW if live else "0x13a2630"),
                ][opens]
                ticks, qualified = base_ticks + index, True
        receipts.append((title, ticks, qualified))
        return reply(title, ticks, ptr, qualified=qualified)

    def key(value):
        if value == "super-w":
            title, _, qualified = receipts[-1]
            assert qualified and title in ("AppleWorks 6", TARGET, "untitled")
        actions.append(value)
        if actions.count("super-o") == 3:
            log.append("[APP] frontApp='SimpleText' modal=0 win=0x111 title='' ticks=5600\n")

    def sleep(delay):
        now[0] += delay
        if delay == 3.0:
            log.append(volume if actions.count("super-o") == 1
                       else LIVE_OPEN if live else PARENT + POST_OPEN + AFTER_UIDUMP)

    def phase(name):
        if name == "app-active":
            raise AppActive

    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", sleep)
    monkeypatch.setattr(smoke.uidump, "_snapshot", fresh)
    vnc = SimpleNamespace(key=key, type_text=lambda text, **_: actions.append(text),
                          capture=lambda _: None)
    with pytest.raises(AppActive):
        apps._simpletext_activity(runner, runner.guarded_client(vnc), tmp_path, phase=phase)
    assert actions == ["super-w", "super-w", "super-w", "untitled", "super-o",
                       "Applications", "super-o", "SimpleText", "super-o"]
    startup_receipt = json.loads((tmp_path / "startup-close.json").read_text())
    assert startup_receipt["outcome"] == "desktop-observed"
    dispatched = [sample for sample in startup_receipt["samples"]
                  if sample["decision"] == "close-dispatched"]
    assert [sample["window"]["title"] for sample in dispatched] == ["AppleWorks 6", TARGET, "untitled"]
    assert dispatched[-1]["first_actionable_window_change"]["window"]["title"] == "Desktop"
    if live:
        assert receipts[5:8] == [
            ("Desktop", 3577, True), ("Desktop", 3578, True), ("untitled", 4056, False),
        ]
        assert receipts[8:] == [
            ("untitled", 4318, True), ("untitled", 4319, True), (TARGET, 4522, False),
            (TARGET, 5498, True), (TARGET, 5499, True), (TARGET, 5500, True),
        ]
        saved = json.loads((tmp_path / "00-finder-path-1-0-foreground.json").read_text())
        assert saved["ticks"] == 5498
        assert saved["nonce"] == saved["uiOwnership"]["nonce"]
        assert saved["windows"][saved["frontWindowIndex"]]["ptr"] == LIVE_WINDOW
    else:
        assert receipts[5:8] == [
            ("Desktop", 3916, True), ("Desktop", 3917, True), ("", 4349, False),
        ]
        assert receipts[8:] == [
            ("untitled", 4908, True), ("untitled", 4909, True), ("9", 5210, False),
            (TARGET, 5251, True), (TARGET, 5252, True),
        ]


def test_default_navigation_still_accepts_921_window_without_qualified_menus(monkeypatch, tmp_path):
    keys = []
    now = [0.0]

    def fresh(_path, *, timeout):
        assert not smoke.uidump._foreground_requests.get()
        snap = (reply("Desktop", 5011, "0xaff8c0") if not keys
                else reply(TARGET, 5210, "0x013a2630"))
        snap.raw["sysVersion"] = "9.2.1"
        return snap

    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))
    monkeypatch.setattr(smoke.uidump, "snapshot", fresh)
    runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda **_: None, log_text=lambda: "")
    runner.action = lambda callback: callback()
    vnc = SimpleNamespace(key=keys.append, type_text=lambda text, **_: keys.append(text),
                          capture=lambda _: None)
    vnc.guarded_keyboard = lambda guard: smoke.LeaseBoundClient(guard, vnc)
    assert smoke._open_finder_path(runner, vnc, tmp_path, (TARGET,)) is None
    assert keys == ["Applications", "super-o"]
    assert not (tmp_path / "startup-close.json").exists()


@pytest.mark.parametrize("change", ["stable", "stale", "replaced", "modal"])
def test_profile_setup_checks_finder_before_timing(monkeypatch, tmp_path, change):
    title = smoke.PHOTOSHOP.folders[-1]
    snapshots = iter([
        reply(title, 100, LIVE_WINDOW, qualified=True),
        reply(title, 100 if change == "stale" else 110,
              LIVE_PARENT if change == "replaced" else LIVE_WINDOW,
              qualified=True, modal=change == "modal"),
    ])
    sent = []
    ui = SimpleNamespace(type_text=lambda text, delay: sent.append(text))
    runner = SimpleNamespace(extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"}, dump_dir=tmp_path,
                             action_with_log=lambda callback: callback(""), verify=lambda **kw: None)
    monkeypatch.setattr(smoke, "_make_driver", lambda *args: ui)
    monkeypatch.setattr(smoke.uidump, "snapshot", lambda *args, **kw: next(snapshots))
    now = [0.0]
    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + 15.0))
    if change == "stable":
        smoke._prepare_photoshop_open(runner, ui, tmp_path)
    else:
        with pytest.raises(RuntimeError, match="Photoshop launch|fresh actionable Finder"):
            smoke._prepare_photoshop_open(runner, ui, tmp_path)
    assert sent == [smoke.PHOTOSHOP.app]


@pytest.mark.parametrize("veto_kind", [
    "pretype-simpletext",
    "posttype-simpletext",
    "posttype-modal",
    "posttype-foreground-budget",
])
def test_profile_setup_refreshes_vetoed_receipt_without_retyping(monkeypatch, tmp_path, veto_kind):
    title = smoke.PHOTOSHOP.folders[-1]
    samples = iter(reply(title, tick, LIVE_WINDOW, qualified=True) for tick in (100, 110, 120))
    sent = []

    def next_snapshot(*_args, **_kwargs):
        snap = next(samples)
        if veto_kind == "posttype-foreground-budget" and snap.raw["ticks"] == 110:
            raise smoke.uidump.ForegroundBudgetExpired("expired-110", {"ticks": 110})
        return snap

    def action_with_log(callback):
        if veto_kind == "pretype-simpletext":
            return callback("[APP] frontApp='SimpleText' modal=0 win=0x111 title='' ticks=105\n")
        if veto_kind == "posttype-simpletext" and sent:
            return callback("[APP] frontApp='SimpleText' modal=0 win=0x111 title='' ticks=115\n")
        if veto_kind == "posttype-modal" and sent:
            return callback(finder(115, title, LIVE_WINDOW, modal=True))
        return callback("")

    ui = SimpleNamespace(snapshot=next_snapshot,
                         type_text=lambda text, delay: sent.append(text))
    runner = SimpleNamespace(extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"},
                             dump_dir=tmp_path, verify=lambda **kw: None,
                             action_with_log=action_with_log)
    monkeypatch.setattr(smoke.uidump, "snapshot", next_snapshot)
    monkeypatch.setattr(smoke, "_make_driver", lambda *args: ui)
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: None)
    smoke._prepare_photoshop_open(runner, ui, tmp_path)
    assert sent == [smoke.PHOTOSHOP.app]
    assert next(samples, None) is None


def test_profile_setup_tolerates_macos922_utility_churn_around_prepare_open(monkeypatch, tmp_path):
    """Replay the macos922-ref-20261229.dsk 30-tick Control Strip + 300-tick Folder Actions churn."""
    title = smoke.PHOTOSHOP.folders[-1]
    now = [0.0]
    sent = []
    boot_log = tmp_path / "boot.log"
    # Finder holds ~9-10/30 ticks and Control Strip Extension holds ~20/30 ticks,
    # with Folder Actions firing every 300 ticks, so every host snapshot round-trip
    # sees newer non-modal blank-titled utility rows in boot.log.
    base_log = (
        finder(995, title, LIVE_WINDOW)
        + strip(1001, "", "0xf497a40")
        + "[APP] frontApp='Folder Actions' modal=0 win=0xf497b00 title='' ticks=1005\n"
    )
    boot_log.write_text(base_log)

    snapshots = iter([
        reply(title, 1000, LIVE_WINDOW, qualified=True),
        reply(title, 1030, LIVE_WINDOW, qualified=True),
    ])

    def fresh(_path, *, timeout, poll):
        snap = next(snapshots)
        ticks = snap.raw["ticks"]
        if ticks == 1030:
            with boot_log.open("a") as stream:
                stream.write(
                    finder(1025, title, LIVE_WINDOW)
                    + strip(1031, "", "0xf497a40")
                    + "[APP] frontApp='Folder Actions' modal=0 win=0xf497b00 title='' ticks=1035\n"
                )
        return snap

    verify_calls = []

    class Guard(LifecycleLeaseGuard):
        def verify(self, *, require_live=True):
            verify_calls.append(require_live)

    runner = smoke.SlotRunner(
        tmp_path / "system.dsk", tmp_path, 3,
        extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"},
    )
    runner.run_dir = tmp_path
    runner.proc = SimpleNamespace(poll=lambda: None)
    runner.guard = Guard(None, 0, 0, tmp_path, "test")
    client = runner.guarded_client(SimpleNamespace(
        type_text=lambda text, delay: sent.append(text),
        key=lambda key: sent.append(key),
    ))

    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))
    monkeypatch.setattr(smoke.uidump, "_snapshot", fresh)

    smoke._prepare_photoshop_open(runner, client, tmp_path)
    assert sent == [smoke.PHOTOSHOP.app]
    assert next(snapshots, None) is None
    assert verify_calls

    # Default _finder_input (without ignore_utility_apps) still vetoes blank-titled
    # Control Strip / Folder Actions churn so #3127 open/settle contracts stay intact.
    now[0] = 0.0
    boot_log.write_text(
        finder(995, title, LIVE_WINDOW)
        + strip(1001, "", "0xf497a40")
    )
    monkeypatch.setattr(
        smoke.uidump, "_snapshot",
        lambda _path, *, timeout, poll: reply(title, 1000, LIVE_WINDOW, qualified=True),
    )
    with pytest.raises(RuntimeError, match="fresh actionable Finder receipt required"):
        smoke._finder_input(runner, client, title, lambda c: sent.append("unexpected"), timeout=0.5)
    assert sent == [smoke.PHOTOSHOP.app]


@pytest.mark.parametrize("bad_row", [
    "[APP] frontApp='Control Strip Extension' modal=1 win=0xf497a40 title='' ticks=1001\n",
    "[APP] frontApp='Folder Actions' modal=1 win=0xf497b00 title='' ticks=1001\n",
    "[APP] frontApp='Control Strip Extension' modal=0 win=0xf497a40 title='9' ticks=1001\n",
    "[APP] frontApp='Folder Actions' modal=0 win=0xf497b00 title='Folder' ticks=1001\n",
    "[APP] frontApp='Control Strip Extension' modal=0 win=0x0 title='' ticks=1001\n",
    f"[APP] frontApp='Control Strip Extension' modal=0 win={LIVE_WINDOW} title='' ticks=1001\n",
    "[APP] frontApp='SimpleText' modal=0 win=0x111 title='' ticks=1001\n",
    finder(1001, smoke.PHOTOSHOP.folders[-1], LIVE_PARENT),
    finder(1001, "Desktop", LIVE_WINDOW),
    "[APP] frontApp='Finder' modal=0",
])
def test_profile_setup_still_vetoes_modal_or_non_utility_conflicts(
        monkeypatch, tmp_path, bad_row):
    title = smoke.PHOTOSHOP.folders[-1]
    now = [0.0]
    sent = []
    boot_log = tmp_path / "boot.log"
    boot_log.write_text(
        finder(995, title, LIVE_WINDOW)
        + strip(1001, "", "0xf497a40")
        + bad_row
    )
    runner = SimpleNamespace(
        extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"},
        dump_dir=tmp_path,
        verify=lambda **kw: None,
        action_with_log=lambda callback: callback(boot_log.read_text()),
    )
    ui = SimpleNamespace(type_text=lambda text, delay: sent.append(text))

    monkeypatch.setattr(smoke.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(smoke.time, "sleep", lambda delay: now.__setitem__(0, now[0] + delay))
    monkeypatch.setattr(
        smoke.uidump, "_snapshot",
        lambda _path, *, timeout, poll: reply(title, 1000, LIVE_WINDOW, qualified=True),
    )

    with pytest.raises(RuntimeError, match="fresh actionable Finder receipt required"):
        smoke._prepare_photoshop_open(runner, ui, tmp_path)
    assert sent == []
