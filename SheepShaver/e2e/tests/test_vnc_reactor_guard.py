"""A Vnc after the process's reactor was stopped refuses at once (sse2e.vnc.reactor_stopped)."""
import subprocess
import sys
import textwrap
from pathlib import Path

import pytest
from vncdotool import api

from sse2e import vnc as vnc_module

E2E = Path(__file__).resolve().parents[1]


def test_stopped_reactor_refuses_before_connecting(monkeypatch):
    monkeypatch.setattr(api.reactor, "_startedBefore", True, raising=False)
    monkeypatch.setattr(api.reactor, "running", False)
    monkeypatch.setattr(api, "connect", lambda *a, **k: pytest.fail("connect was attempted"))
    assert vnc_module.reactor_stopped()
    with pytest.raises(vnc_module.VncReactorStopped, match="fresh process"):
        vnc_module.Vnc(port=5999)


def test_unstarted_or_running_reactor_still_connects(monkeypatch):
    calls = []
    monkeypatch.setattr(api, "connect", lambda *a, **k: calls.append(a) or object())
    for started, running in ((False, False), (True, True)):
        monkeypatch.setattr(api.reactor, "_startedBefore", started, raising=False)
        monkeypatch.setattr(api.reactor, "running", running)
        assert not vnc_module.reactor_stopped()
        vnc_module.Vnc(port=5999)
    assert len(calls) == 2


def test_real_twisted_reactor_after_shutdown_is_detected():
    # The real lifecycle, in a child so this test process's reactor is never started:
    # start vncdotool's reactor thread, stop it the way Vnc.close() does, then ask again.
    code = textwrap.dedent("""
        import threading, time
        from vncdotool import api
        from sse2e import vnc
        assert not vnc.reactor_stopped()
        api.connect("127.0.0.1::1", timeout=1)   # starts the reactor thread; nothing listens
        deadline = time.monotonic() + 10
        while not api.reactor.running and time.monotonic() < deadline:
            time.sleep(0.05)
        assert api.reactor.running
        vnc.shutdown()
        try:
            vnc.Vnc(port=1)
        except vnc.VncReactorStopped:
            print("REFUSED")
    """)
    out = subprocess.run([sys.executable, "-c", code], cwd=E2E, capture_output=True,
                         text=True, timeout=60)
    assert "REFUSED" in out.stdout, out.stderr
