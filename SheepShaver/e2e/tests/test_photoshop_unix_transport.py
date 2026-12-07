"""Private Unix navigation with the foreground file handshake and real keyboard."""
import json

import pytest
from PIL import Image

import run_photoshop_smoke as smoke
from sse2e import session, uidump
from sse2e.vnc import Vnc
from test_photoshop_private_navigation import snapshot


@pytest.mark.parametrize("case", [
    "stable", "recovery", "foreground-budget", "pending-restoration", "pending-selection", "pending-opened",
    "select-reauthorization", "open-reauthorization", "rollover", "expiry", "wire-error",
])
def test_foreground_unix_navigation(case, tmp_path, monkeypatch):
    now = [0.0]
    requests, keys = [], []
    refused = set()
    owned = True
    lost = session.LifecycleLeaseError("generation changed")
    uncertain = TimeoutError("wire completion unknown")

    def verify(*_, **kwargs):
        if not owned:
            raise lost

    runner = object.__new__(session.SlotRunner)
    runner.guard = session.LifecycleLeaseGuard(None, 1, 1, tmp_path, "unix")
    runner.dump_dir = tmp_path
    runner.log_text = lambda: (
        "[READY]\n[EXTFS-NEWWORLD] install mounted\n"
        "[APP] frontApp='Finder' modal=0 win=0x1 title='AppleWorks 6' ticks=1")
    monkeypatch.setattr(session, "revalidate_lifecycle_lease", verify)
    request_file = tmp_path / "ns_ui.req"

    def advance(delay):
        now[0] += delay
        if not request_file.exists():
            return
        req = json.loads(request_file.read_text())
        nonce = req["nonce"]
        assert req["ownership"] == "foreground-v1"
        if requests and nonce == requests[-1]:
            return
        assert nonce not in requests
        requests.append(nonce)
        phase = "opened" if "super-o" in keys else "selection" if keys else "restoration"
        if case in ("recovery", f"pending-{phase}") and phase not in refused:
            refused.add(phase)
            raw = {"nonce": nonce, "snapshotStatus": "UNAVAILABLE", "snapshotReason": "guest-read-refused"}
        elif case == "foreground-budget" and phase not in refused:
            refused.add(phase)
            raw = snapshot(nonce=nonce, ticks=len(requests)).raw
            raw["uiOwnership"].update(status="UNQUALIFIED", reason="foreground-budget")
        elif case == f"pending-{phase}":
            return  # No matching done receipt, so this nonce must remain pending.
        elif (case, len(requests)) in (("select-reauthorization", 4), ("open-reauthorization", 6)):
            raw = {"nonce": nonce, "snapshotStatus": "UNAVAILABLE", "snapshotReason": "one-shot"}
        else:
            raw = snapshot("Unix" if phase == "opened" else "Desktop",
                           nonce=nonce, ticks=len(requests), opened=phase == "selection").raw
        (tmp_path / "ns_ui.A.json").write_text(json.dumps(raw))
        (tmp_path / "ns_ui.done").write_text(json.dumps({"nonce": nonce}))

    monkeypatch.setattr(uidump.time, "monotonic", lambda: now[0])
    monkeypatch.setattr(uidump.time, "sleep", advance)
    monkeypatch.setattr(smoke.ocr, "read", lambda *_, **kw: "Unix")

    class Client:
        @property
        def keyPress(self):
            if case == "expiry" and keys:
                now[0] = 60
            return self.send

        def send(self, key):
            nonlocal owned
            keys.append(key)
            if case == "rollover":
                owned = False
            if case == "wire-error":
                raise uncertain

    wire = object.__new__(Vnc)
    wire._client = Client()
    wire.capture = lambda path: Image.new("RGB", (640, 480)).save(path)

    def run():
        with uidump.foreground_snapshots():
            smoke._open_finder_path(runner, wire, tmp_path, ("Unix",), private_unix=True)

    typed = ["shift-u", "n", "i", "x"]
    if case.startswith("pending-"):
        with pytest.raises(TimeoutError) as error:
            run()
        assert len(requests) >= 2
        assert requests[-1] in str(error.value)
        assert json.loads(request_file.read_text())["nonce"] == requests[-1]
        assert isinstance(error.value.__cause__, uidump.SnapshotUnavailable)
        assert error.value.__cause__.raw["nonce"] == requests[-2]
        assert "guest-read-refused" in error.value.private_unix_refusal
        assert requests[-2] in error.value.private_unix_refusal
        assert not (tmp_path / "ns_ui.done").exists()
        assert keys == {"pending-restoration": [], "pending-selection": typed,
                        "pending-opened": [*typed, "super-o"]}[case]
        assert now[0] < 6
    elif case.endswith("reauthorization"):
        with pytest.raises(uidump.SnapshotUnavailable, match="one-shot"):
            run()
        assert len(requests) == (4 if case.startswith("select") else 6)
        assert keys == ([] if case.startswith("select") else typed)
    elif case in ("rollover", "expiry", "wire-error"):
        with pytest.raises((session.LifecycleLeaseError, RuntimeError, TimeoutError)) as error:
            run()
        if case != "expiry":
            assert error.value is (lost if case == "rollover" else uncertain)
        assert keys == ["shift-u"]
    else:
        run()
        assert keys == [*typed, "super-o"]
        assert now[0] < 60
        assert len(refused) == (3 if case in ("recovery", "foreground-budget") else 0)
