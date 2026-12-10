"""#2326: the lifecycle lease wait covers our own --exclusive wrapper's host-lease drain."""
from __future__ import annotations

import pytest

import run_appleworks_install
import run_newworld
from sse2e import session


class _Proc:
    pid = 50

    def poll(self):
        return None


def _host_lease(tmp_path, monkeypatch, owner: int):
    holders = tmp_path / "hostx" / "holders"
    holders.mkdir(parents=True)
    (holders / str(owner)).write_text(f"pid={owner}\nmode=exclusive\n")
    monkeypatch.delenv("NS_BOOT_FLOCK_ROOT", raising=False)
    monkeypatch.delenv("NS_BOOT_SHARED_ROOT", raising=False)
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_ROOT", str(tmp_path / "hostx"))


def _wait(tmp_path, timeout=0.05):
    (tmp_path / "slots").mkdir(exist_ok=True)
    return run_newworld.wait_for_lifecycle_lease(
        _Proc(), invocation_start=1000, expected_binary=tmp_path / "SheepShaver",
        expected_label="diag", timeout=timeout, slots_root=tmp_path / "slots")


def test_own_wrapper_draining_extends_the_wait_up_to_its_bound(tmp_path, monkeypatch, virtual_time):
    clock = virtual_time(session)
    # relay 50 -> wrapper 60 holds the host lease while it drains other emulators.
    monkeypatch.setattr(run_newworld, "_host_processes",
                        lambda: {50: {"ppid": 1}, 60: {"ppid": 50}})
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_WAIT_SECONDS", "1")
    _host_lease(tmp_path, monkeypatch, owner=60)
    with pytest.raises(run_newworld.LifecycleLeaseNotPublished, match="still held the host-exclusive lease"):
        _wait(tmp_path)
    assert clock.sleeps == [0.02] * 3 + [1.0, 1.0]


def test_a_foreign_host_lease_never_extends_the_wait(tmp_path, monkeypatch, virtual_time):
    clock = virtual_time(session)
    # 70 is not a descendant of our relay 50: someone else's exclusive run.
    monkeypatch.setattr(run_newworld, "_host_processes",
                        lambda: {50: {"ppid": 1}, 70: {"ppid": 1}})
    _host_lease(tmp_path, monkeypatch, owner=70)
    with pytest.raises(run_newworld.LifecycleLeaseError, match="no slot lease from this invocation within"):
        _wait(tmp_path)
    assert clock.sleeps == [0.02] * 3


def test_no_host_lease_reports_our_missing_lease_not_a_foreign_refusal(tmp_path, monkeypatch, virtual_time):
    virtual_time(session)
    monkeypatch.setattr(run_newworld, "_host_processes", lambda: {50: {"ppid": 1}})
    monkeypatch.setenv("NS_HOST_EXCLUSIVE_ROOT", str(tmp_path / "absent"))
    with pytest.raises(run_newworld.LifecycleLeaseError) as exc:
        _wait(tmp_path)
    assert str(exc.value).startswith("no slot lease from this invocation within")


def test_appleworks_scores_a_lease_refusal_inconclusive(tmp_path, capsys):
    result: dict[str, object] = {}
    code = run_appleworks_install._report_failure(
        None, tmp_path, result,
        run_newworld.LifecycleLeaseNotPublished("no slot lease from this invocation within 25 s"),
        label="AppleWorks workload", log_name="emulator.log")
    assert code == 4
    assert result["verdict"] == "INCONCLUSIVE"
    assert "no slot lease" in result["lease_refusal"]
    assert "INCONCLUSIVE: AppleWorks workload" in capsys.readouterr().out
