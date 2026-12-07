"""Test setup for injecting a constructor into a runner entry point."""

from sse2e import session
from sse2e.session import SlotRunner


def stub_runner_constructor(monkeypatch, module, factory):
    # Attribute writes on compatibility shims also replace session.SlotRunner.
    # Patch the name used by the entry point so ownership checks keep the real type.
    monkeypatch.setitem(vars(module), "SlotRunner", factory)
    assert session.SlotRunner is SlotRunner
