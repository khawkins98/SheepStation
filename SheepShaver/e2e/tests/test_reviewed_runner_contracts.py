"""Static wiring at the bound-run boundaries reviewed in #3582 and #3587.

These checks cover the named statement blocks only. They complement the behavioral
tests for classifier verdicts, teardown and receipt contents. Discovery before a
lease is bound has a different contract. We reject preceding return/raise statements
in the same block, without inferring reachability through arbitrary branches or calls.
Receipt checks identify the argument expression, without tracking runtime dict mutations.
"""
import ast
from pathlib import Path

import pytest


E2E = Path(__file__).resolve().parents[1]


def function(filename, *names):
    scope = ast.parse((E2E / filename).read_text(), filename)
    for name in names:
        # The installer's callback is declared inside an if. Stop at other
        # lexical scopes so a decoy in another function cannot satisfy the lint.
        candidates = [node for node in statements(scope.body)
                      if isinstance(node, (ast.ClassDef, ast.FunctionDef)) and node.name == name]
        assert len(candidates) == 1, (filename, name)
        scope = candidates[0]
    return scope


def statements(body):
    for node in body:
        yield node
        if not isinstance(node, (ast.ClassDef, ast.FunctionDef, ast.AsyncFunctionDef, ast.Lambda)):
            yield from statements(ast.iter_child_nodes(node))


def direct(body, kind, **fields):
    matches = [node for node in body if isinstance(node, kind)
               and all(ast.unparse(getattr(node, key)) == value for key, value in fields.items())]
    assert len(matches) == 1, (kind.__name__, fields)
    assert_reachable(body, matches[0])
    return matches[0]


def assert_reachable(body, site):
    before = body[:body.index(site)]
    assert not any(isinstance(node, (ast.Return, ast.Raise)) for node in before), "unreachable site"


def lease_handler(scope, exception):
    handlers = [handler for node in scope.body if isinstance(node, ast.Try)
                for handler in node.handlers if handler.type and ast.unparse(handler.type) == exception]
    assert len(handlers) == 1, exception
    return handlers[0]


def test_newworld_bound_lease_reaches_finish():
    filename = "run_newworld.py"
    main = function(filename, "main")
    # Other nested handlers include cleanup after SIGTERM; only this outer
    # handler routes the run's primary refusal through finish.
    handler = lease_handler(main, "LifecycleLeaseError")
    direct(handler.body, ast.Return, value=f"finish(*lease_failure({handler.name}))")
    check_newworld_decision(function(filename, "main", "lease_failure"))


def check_newworld_decision(classify):
    record = direct(classify.body, ast.Assign, value="session.classify_lease_refusal(owner, exc)")
    assert [ast.unparse(target) for target in record.targets] == ["record"]
    failed = direct(classify.body, ast.If, test="record['verdict'] == 'FAIL'")
    direct(failed.body, ast.Return, value="('FAIL', str(record['reason']), 1)")


def test_newworld_rejects_unconditional_refusal_before_crash_decision():
    classify = function("run_newworld.py", "main", "lease_failure")
    decision = direct(classify.body, ast.If, test="record['verdict'] == 'FAIL'")
    classify.body.insert(classify.body.index(decision), ast.parse("return 'INCONCLUSIVE', str(exc), 4").body[0])
    with pytest.raises(AssertionError, match="unreachable site"):
        check_newworld_decision(classify)


def test_installer_bound_verification_keeps_lease_exception():
    filename = "sse2e/install_evidence.py"
    verify = function(filename, "remember_installer_launch", "installer_pid")
    handler = lease_handler(verify, "_n().run_newworld.LifecycleLeaseError")
    direct(handler.body, ast.Raise, exc=f"InstallerLeaseRefusal({handler.name}, owner)")
    init = function(filename, "InstallerLeaseRefusal", "__init__")
    assignment = direct(init.body, ast.Assign, value="_n().session.classify_lease_refusal(owner, exc)")
    assert [ast.unparse(target) for target in assignment.targets] == ["self.record"]


def test_installer_classified_crash_exits_one():
    cleanup = function("run_native_atapi_install.py", "main", "run_and_cleanup")
    handler = direct([h for h in statements(cleanup.body) if isinstance(h, ast.ExceptHandler) and h.type],
                     ast.ExceptHandler, type="BaseException")
    refusal = direct(handler.body, ast.If, test=f"isinstance({handler.name}, InstallerLeaseRefusal)")
    crash = direct(refusal.body, ast.If, test=f"{handler.name}.record['verdict'] == 'FAIL'")
    direct(crash.body, ast.Return, value="1")
    direct(refusal.body, ast.Return, value="4")


def check_benchmark(handler):
    assignment = direct(handler.body, ast.Assign, value=f"classify_lease_refusal(runner, {handler.name})")
    assert [ast.unparse(target) for target in assignment.targets] == ["record"]
    decision = direct(handler.body, ast.Assign, value="record['verdict'] == 'FAIL'")
    assert [ast.unparse(target) for target in decision.targets] == ["guest_exit"]
    failed = direct(handler.body, ast.If, test="guest_exit")
    direct(failed.body, ast.Return, value="1")


def test_benchmark_guest_exit_uses_failure_code():
    handler = lease_handler(function("run_newworld_benchmark.py", "_single_run"), "LifecycleLeaseError")
    check_benchmark(handler)
    failed = direct(handler.body, ast.If, test="guest_exit")
    failure_return = direct(failed.body, ast.Return, value="1")
    failure_return.value = ast.Constant(3)
    with pytest.raises(AssertionError):
        check_benchmark(handler)



def test_benchmark_rejects_classifier_decoy_in_other_branch():
    handler = lease_handler(function("run_newworld_benchmark.py", "_single_run"), "LifecycleLeaseError")
    assignment = direct(handler.body, ast.Assign, value="classify_lease_refusal(runner, exc)")
    handler.body[handler.body.index(assignment)] = ast.If(
        test=ast.Constant(False), body=[assignment], orelse=[])
    with pytest.raises(AssertionError):
        check_benchmark(handler)


# Guards on collection/publishing are deliberate: receipts need a bound runner,
# and Photoshop and the workload runner have explicit failure-only blocks.
@pytest.mark.parametrize(("filename", "entry", "failure_guard"), [
    ("run_apps_922.py", "main", None),
    ("run_appleworks_smoke.py", "_run_smoke", None),
    ("run_photoshop_smoke.py", "_run_smoke", "'error' in result"),
    ("run_newworld_workload.py", "_single_run", "failure is not None"),
])
def test_failure_cleanup_collects_and_publishes(filename, entry, failure_guard):
    owner = function(filename, entry)
    cleanup, = [node.finalbody for node in owner.body if isinstance(node, ast.Try) and node.finalbody]
    block = direct(cleanup, ast.If, test="runner is not None").body
    if failure_guard:
        block = direct(block, ast.If, test=failure_guard).body
    payload = ("{'schema_version': 2, 'workload': name, **failure}"
               if filename == "run_newworld_workload.py" else "result")
    publication = check_receipts(block, only_if_missing=failure_guard is None, payload=payload)
    for early_exit in ("return 4", "raise RuntimeError()"):
        blocked = block.copy()
        blocked.insert(block.index(publication), ast.parse(early_exit).body[0])
        with pytest.raises(AssertionError, match="unreachable site"):
            check_receipts(blocked, only_if_missing=failure_guard is None, payload=payload)
    # Dropping the failure record still calls the publisher, but loses the verdict.
    original = publication.value.args[1]
    publication.value.args[1] = ast.Dict(keys=[], values=[])
    with pytest.raises(AssertionError, match="receipt arguments"):
        check_receipts(block, only_if_missing=failure_guard is None, payload=payload)
    publication.value.args[1] = original
    # A PASS-only call still exists in the AST but no longer covers this failure block.
    block[block.index(publication)] = ast.If(
        test=ast.parse("result['verdict'] == 'PASS'", mode="eval").body, body=[publication], orelse=[])
    with pytest.raises(AssertionError):
        check_receipts(block, only_if_missing=failure_guard is None, payload=payload)


def check_receipts(block, only_if_missing, payload):
    assignments = [node for node in block if isinstance(node, ast.Assign)
                   and [ast.unparse(t) for t in node.targets] == ["receipts"]]
    assignment, = assignments
    call = assignment.value
    if only_if_missing:
        assert isinstance(call, ast.IfExp) and ast.unparse(call.test) == "'bootLogReceipts' not in result"
        assert ast.unparse(call.orelse) == "None"
        call = call.body
    assert isinstance(call, ast.Call) and ast.unparse(call.func) == "fast_path.journey_receipts"
    assert [ast.unparse(arg) for arg in call.args] == ["runner"]
    publications = [node for node in block[block.index(assignment) + 1:]
                    if isinstance(node, ast.Expr) and isinstance(node.value, ast.Call)
                    and ast.unparse(node.value.func) == "fast_path.publish_journey_receipts"]
    assert len(publications) == 1
    assert_reachable(block, publications[0])
    args = publications[0].value.args
    assert [ast.unparse(arg) for arg in args] == ["artifacts", payload, "receipts"], "receipt arguments"
    return publications[0]
