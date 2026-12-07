import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

from sse2e import phase_attempt
from sse2e.phase_attempt import AttemptError, prepare_attempt, read_receipt, run_phase


def child(tmp_path: Path, body: str) -> list[str]:
    script = tmp_path / f"child-{len(list(tmp_path.glob('child-*')))}.py"
    script.write_text("import json, os, pathlib, sys\n" + body)
    return [sys.executable, str(script)]


def publish(expression: str, *, exit_code: int) -> str:
    return (
        "root = pathlib.Path(os.environ['NS_PHASE_ATTEMPT_ROOT'])\n"
        f"result = {expression}\n"
        "(root / 'phase-result.json').write_text(json.dumps(result))\n"
        f"sys.exit({exit_code})\n"
    )


def result(failure_class: str, changed: bool, detail: str = "control") -> str:
    return ("{'schema': 1, 'attempt_id': os.environ['NS_PHASE_ATTEMPT_ID'], "
            f"'failure_class': '{failure_class}', 'changed_phase_started': {changed}, "
            f"'detail': '{detail}'}}")


def test_pass_has_unique_resources_private_disk_and_durable_receipt(tmp_path):
    source = tmp_path / "source.dsk"
    source.write_bytes(b"pristine")
    summary = run_phase(tmp_path / "run", "positive", child(tmp_path,
                        publish(result("product", True), exit_code=0)), disk_sources=[source])

    attempt = summary["attempts"][0]
    assert attempt["verdict"] == "PASS"
    records = read_receipt(Path(attempt["root"]) / "artifacts/phase-receipt.jsonl")
    assert [record["event"] for record in records] == [
        "attempt-created", "preflight-pass", "phase-start", "process-owned",
        "phase-result", "cleanup", "terminal", "retry-decision"]
    assert records[4]["output_drained"] is True
    created = records[0]
    assert created["disks"][0]["source_sha256"] == created["disks"][0]["clone_sha256"]
    assert Path(created["disks"][0]["source"]).read_bytes() == b"pristine"
    owned = created["ownership"]
    assert len({owned["artifacts"], owned["app_data"], owned["sockets"]}) == 3


def test_bound_listener_is_inherited_without_release_rebind_gap(tmp_path):
    body = (
        "sock = __import__('socket').socket(fileno=int(os.environ['NS_PHASE_LISTENER_FD']))\n"
        "expected = ('127.0.0.1', int(os.environ['NS_PHASE_PORT']))\n"
        "assert sock.getsockname() == expected\n"
        "sock.listen(1)\n"
        + publish(result("product", True, "listener inherited"), exit_code=0)
    )
    summary = run_phase(tmp_path / "run-listener", "listener", child(tmp_path, body))
    assert summary["attempts"][0]["verdict"] == "PASS"
    receipt = Path(summary["attempts"][0]["root"]) / "artifacts/phase-receipt.jsonl"
    owned = next(record for record in read_receipt(receipt) if record["event"] == "process-owned")
    assert owned["listener"] == {
        "host": "127.0.0.1", "port": int(owned["listener"]["port"]),
        "handoff": "inherited-bound-fd",
    }


def test_only_positive_prechange_infrastructure_failure_retries_once(tmp_path):
    body = (
        "root = pathlib.Path(os.environ['NS_PHASE_ATTEMPT_ROOT'])\n"
        "marker = root.parents[1] / 'calls'\n"
        "count = int(marker.read_text()) if marker.exists() else 0\n"
        "marker.write_text(str(count + 1))\n"
        "classification = 'infrastructure' if count == 0 else 'product'\n"
        "changed = count != 0\n"
        "record = {'schema': 1, 'attempt_id': os.environ['NS_PHASE_ATTEMPT_ID'], "
        "'failure_class': classification, 'changed_phase_started': changed}\n"
        "if classification == 'infrastructure': record['infrastructure_control'] = "
        "{'name': 'fixture-host-preflight', 'observed': True, 'changed_phase_absent': True}\n"
        "(root / 'phase-result.json').write_text(json.dumps(record))\n"
        "sys.exit(7 if count == 0 else 0)\n"
    )
    summary = run_phase(tmp_path / "run", "retry", child(tmp_path, body))
    assert [attempt["verdict"] for attempt in summary["attempts"]] == ["INCONCLUSIVE", "PASS"]
    assert len({attempt["attempt_id"] for attempt in summary["attempts"]}) == 2
    assert summary["selected_attempt"] == summary["attempts"][1]["attempt_id"]
    assert "verdict" not in summary  # evidence from the two attempts is never combined


@pytest.mark.parametrize("failure_class,changed", [
    ("product", True), ("infrastructure", True), ("inconclusive", False),
])
def test_product_late_infrastructure_and_uncontrolled_failures_never_retry(
        tmp_path, failure_class, changed):
    summary = run_phase(tmp_path / f"run-{failure_class}-{changed}", "negative",
                        child(tmp_path, publish(result(failure_class, changed), exit_code=9)))
    assert len(summary["attempts"]) == 1


def test_missing_or_wrong_attempt_result_is_inconclusive_without_retry(tmp_path):
    wrong = "{'schema': 1, 'attempt_id': 'another-attempt', 'failure_class': " \
            "'infrastructure', 'changed_phase_started': False}"
    summary = run_phase(tmp_path / "run", "identity",
                        child(tmp_path, publish(wrong, exit_code=8)))
    assert len(summary["attempts"]) == 1
    assert summary["attempts"][0]["failure_class"] == "inconclusive"


def test_uncontrolled_infrastructure_label_cannot_authorize_retry(tmp_path):
    summary = run_phase(tmp_path / "run", "uncontrolled",
                        child(tmp_path, publish(result("infrastructure", False), exit_code=8)))
    assert len(summary["attempts"]) == 1
    assert summary["attempts"][0]["failure_class"] == "inconclusive"


def test_receipt_reader_rejects_truncated_final_event(tmp_path):
    receipt = tmp_path / "receipt.jsonl"
    receipt.write_text('{"schema":1,"event":"ok"}\n{"schema":1')
    with pytest.raises(AttemptError, match="truncated"):
        read_receipt(receipt)


def test_preflight_refuses_root_collision_and_symlink_disk(tmp_path):
    run_root = tmp_path / "run"
    (run_root / "attempts" / "phase-1-fixed").mkdir(parents=True)
    # UUIDs make normal collisions unreachable; monkeypatch the source of identity to prove the
    # preflight fails closed rather than cleaning an ownership-unknown path.
    import sse2e.phase_attempt as phase_attempt
    original = phase_attempt.uuid.uuid4
    phase_attempt.uuid.uuid4 = lambda: type("U", (), {"hex": "fixed"})()
    try:
        with pytest.raises(FileExistsError):
            prepare_attempt(run_root, "phase", 1)
    finally:
        phase_attempt.uuid.uuid4 = original

    source = tmp_path / "disk"
    source.write_bytes(b"disk")
    link = tmp_path / "link"
    link.symlink_to(source)
    with pytest.raises(AttemptError, match="non-symlink"):
        prepare_attempt(tmp_path / "other", "phase", 1, [link])


@pytest.mark.parametrize("phase", ["", ".", "..", "../../escape", "/tmp/escape", "a/b"])
def test_preflight_refuses_phase_paths_outside_attempt_ownership(tmp_path, phase):
    run_root = tmp_path / "run"
    with pytest.raises(AttemptError, match="one portable path component"):
        prepare_attempt(run_root, phase, 1)

    # Validation precedes mkdir: neither the owned attempts root nor a traversal target exists.
    assert not (run_root / "attempts").exists()
    assert not (tmp_path / "escape-1").exists()


def test_preflight_refuses_disk_mutated_between_digest_and_clone(tmp_path, monkeypatch):
    """A source/clone mismatch must fail before any preflight-pass can be published."""
    import sse2e.phase_attempt as phase_attempt

    source = tmp_path / "source.dsk"
    source.write_bytes(b"before")
    original_clone = phase_attempt._clone

    def mutate_then_clone(source_path, target_path):
        source_path.write_bytes(b"after")
        original_clone(source_path, target_path)

    monkeypatch.setattr(phase_attempt, "_clone", mutate_then_clone)
    with pytest.raises(AttemptError, match="disk clone identity mismatch"):
        prepare_attempt(tmp_path / "run", "mutated", 1, [source])

    receipts = list((tmp_path / "run").rglob("phase-receipt.jsonl"))
    assert not receipts or all(
        "preflight-pass" not in receipt.read_text() for receipt in receipts
    )


def test_cleanup_does_not_signal_unrelated_process(tmp_path):
    unrelated = subprocess.Popen([sys.executable, "-c", "import time; time.sleep(30)"])
    try:
        summary = run_phase(tmp_path / "run", "scope",
                            child(tmp_path, publish(result("product", True), exit_code=2)))
        assert summary["attempts"][0]["verdict"] == "FAIL"
        assert unrelated.poll() is None
    finally:
        unrelated.terminate()
        unrelated.wait()


def test_detached_descendant_is_explicitly_unmeasured(tmp_path, monkeypatch):
    """A setsid descendant is outside portable PGID containment; never claim full cleanup."""
    pid_path = tmp_path / "detached.pid"
    ready = tmp_path / "detached-ready"
    command = (
        "import pathlib,time; print('detached inherited stdout', flush=True); "
        f"pathlib.Path({str(ready)!r}).touch(); time.sleep(30)"
    )
    monkeypatch.setattr(phase_attempt, "OUTPUT_DRAIN_TIMEOUT_S", .1)
    body = (
        f"pid_path = pathlib.Path({str(pid_path)!r})\n"
        f"detached = __import__('subprocess').Popen([sys.executable, '-c', {command!r}], "
        "start_new_session=True)\n"
        "pid_path.write_text(str(detached.pid))\n"
        "import time\n"
        f"while not pathlib.Path({str(ready)!r}).exists():\n"
        "    time.sleep(.01)\n"
        + publish(result("product", True), exit_code=0)
    )
    try:
        summary = run_phase(tmp_path / "run-detached", "detached", child(tmp_path, body),
                            timeout=5)
        os.kill(int(pid_path.read_text()), 0)
        artifacts = Path(summary["attempts"][0]["root"]) / "artifacts"
        assert "detached inherited stdout" in (artifacts / "phase-output.log").read_text()
        events = {record["event"]: record for record in read_receipt(artifacts / "phase-receipt.jsonl")}
        assert events["phase-result"]["output_drained"] is False
        cleanup = events["cleanup"]
        assert cleanup["measured_scope_complete"] is True
        assert cleanup["detached_descendant_ownership"] == "UNMEASURED"
        assert cleanup["complete"] is False
    finally:
        if pid_path.exists():
            try:
                os.kill(int(pid_path.read_text()), 15)
            except ProcessLookupError:
                pass


def test_an_instantly_exiting_child_is_owned_without_querying_its_group(tmp_path, monkeypatch):
    """Regression: os.getpgid() on an already-exited child raised ProcessLookupError on macOS.

    The child's session/group id is its pid (start_new_session=True), so the harness must not
    depend on the kernel still knowing it. The query is made to fail outright here, and a
    child that exits at once is run repeatedly, which raced on a loaded host before."""
    import sse2e.phase_attempt as phase_attempt

    def zombie_getpgid(_pid):
        raise ProcessLookupError(3, "No such process")

    monkeypatch.setattr(phase_attempt.os, "getpgid", zombie_getpgid)
    for ordinal in range(5):
        summary = run_phase(tmp_path / f"run-instant-{ordinal}", "instant",
                            child(tmp_path, publish(result("product", True), exit_code=0)))
        attempt = summary["attempts"][0]
        assert attempt["verdict"] == "PASS"
        records = read_receipt(Path(attempt["root"]) / "artifacts/phase-receipt.jsonl")
        owned = next(r for r in records if r["event"] == "process-owned")
        assert owned["pgid"] == owned["pid"]
        cleanup = next(r for r in records if r["event"] == "cleanup")
        assert cleanup["scope"]["pgid"] == owned["pid"]
        assert cleanup["process_group_alive"] is False
