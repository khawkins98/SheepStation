from pathlib import Path

import pytest

import run_ati_video as ati


@pytest.mark.parametrize("arm,pin,system,state,extra,problem", [
    ("guest-controlled", None, ati.DEFAULT_SYSTEM, True, "[XLATE] VM-SHADOW DECLINED", None),
    ("hybrid", "1", ati.DEFAULT_SYSTEM, True, "[VM-STATE] decision=declined", None),
    ("hybrid", None, ati.DEFAULT_SYSTEM, True, "", "decision=declined"),
    ("hybrid", None, Path("custom"), True, "", None),
    ("hybrid", None, Path("custom"), False, "", "state="),
    ("guest-controlled", "1", Path("custom"), True, "", "expected policy=hybrid"),
    ("guest-controlled", None, Path("custom"), True, "[VM-STATE] decision=declined", "declined"),
    ("", None, Path("custom"), False, "", "missing [VM-STATE] policy="),
])
def test_completed_display(monkeypatch, arm, pin, system, state, extra, problem):
    monkeypatch.delenv("NS_M18_GUEST_VM_OFF", raising=False)
    env = [f"NS_M18_GUEST_VM_OFF={pin}"] if pin else []
    profile = ati.profiles.resolve_profile(ati.PROFILE, extra_env=env)
    text = f"[VM-STATE] policy={arm} source=test (#1897, #3451)\n"
    if state:
        text += f"[VM-STATE] state={arm}\n"
    failures = []
    ati.qualify_vm(text + extra, profile, system, failures, None)
    if problem:
        assert any(problem in reason for reason in failures)
    else:
        assert failures == []


@pytest.mark.parametrize("prior,unproven", [(["guest exited"], None), ([], "missing device")])
def test_prior_outcome(prior, unproven):
    failures = prior.copy()
    ati.qualify_vm("", None, ati.DEFAULT_SYSTEM, failures, unproven)
    assert failures == prior
