"""Static wiring for the scoring sites landed in #3592, #3593, #3600 and #3601.

Follow only the named statement blocks. Earlier failure/refusal returns, legacy
profiles and non-scoring reports have different contracts. Runtime provenance,
conditional reachability and policy semantics belong to the behavioral tests.
"""
import ast
from pathlib import Path

import pytest


E2E = Path(__file__).resolve().parents[1]
APP_POLICY = "vm_policy.policy_failures(log, expect=expect, disk_asks_for_vm=disk_asks_for_vm)"
PS_PROFILE = "coherent_vmon or vmon or PROFILE == 'newworld-e2e-v0228'"


def function(filename, *names):
    scope = ast.parse((E2E / filename).read_text(), filename)
    for name in names:
        scope, = [node for node in scope.body if isinstance(node, ast.FunctionDef) and node.name == name]
    return scope.body


def block(body, kind, condition=None):
    node, = [item for item in body if isinstance(item, kind)
             and (condition is None or ast.unparse(item.test) == condition)]
    reachable(body, node)
    return node.body


def reachable(body, node):
    assert not any(isinstance(item, (ast.Raise, ast.Return)) for item in body[:body.index(node)])


def statement(body, source):
    expected = ast.dump(ast.parse(source).body[0])
    matches = [node for node in body if ast.dump(node) == expected]
    assert len(matches) == 1, source
    reachable(body, matches[0])
    return matches[0]


@pytest.mark.parametrize(("filename", "helper", "call"), [
    ("run_newworld.py", "qualify_vm_result",
     "vm_policy.policy_failures(owned_log, expect=expect, disk_asks_for_vm=None)"),
    ("run_appleworks_install.py", "_finish_pass", "vm_policy.policy_failures(log)"),
    ("run_ati_video.py", "qualify_vm",
     "vm_policy.policy_failures(text, expect=expect, disk_asks_for_vm=known_request)"),
    ("run_appleworks_smoke.py", "qualify_workload_vm", APP_POLICY),
    ("run_newworld_workload.py", "qualify_workload_vm", APP_POLICY),
    ("sse2e/photoshop_evidence.py", "_qualify_vm",
     "_s().vm_policy.policy_failures(log, expect=policy, disk_asks_for_vm=True if source == _s().DEFAULT_DISK.resolve() else None)"),
])
def test_policy_failures_feed_the_scoring_decision(filename, helper, call):
    body = function(filename, helper)
    # ATI contributes to the caller's existing failure list. The others consume
    # their own failure list before returning a successful score or receipt.
    if helper == "qualify_vm":
        expected = f"failures.extend({call})"
    else:
        expected = f"failures = {call}"
    check = statement(body, expected)
    if helper != "qualify_vm":
        on_failure = block(body[body.index(check) + 1:], ast.If, "failures")
        if helper == "qualify_vm_result":
            statement(on_failure, '''return "FAIL", "VM policy qualification failed: " + "; ".join(failures), 3''')
        else:
            assert isinstance(on_failure[0], ast.Raise)
        if helper == "_finish_pass":
            passed = statement(body, "_record_pass(runner, result)")
            assert on_failure[0].lineno < passed.lineno
    # Reading policy supplies evidence but never enforces the policy predicate.
    replaced = ast.parse(expected.replace("vm_policy.policy_failures", "vm_policy.read")).body[0]
    mutated = body.copy()
    mutated[body.index(check)] = replaced
    with pytest.raises(AssertionError):
        statement(mutated, expected)


def check_newworld_finish(finish):
    check = statement(finish, """verdict, reason, code = qualify_vm_result(
        result, verdict, reason, code, owned_log, resolved_profile,
        vm_treatment_unset=args.vm_treatment_unset)""")
    tail = finish[finish.index(check) + 1:]
    verdict = statement(tail, "result['verdict'] = verdict")
    published = statement(tail, "code = publish_timing_result(artifact_dir, result, code, label='timing')")
    assert tail.index(verdict) < tail.index(published)
    returned = statement(tail[tail.index(published) + 1:], "return code")
    assert returned is finish[-1]
    # The publisher may downgrade a successful qualification on a write failure.
    # Both segments must preserve their incoming code. This checks lexical writes
    # only in this bounded tail, without evaluating conditions or called helpers.
    for node in tail:
        if node is not published:
            assert not any(isinstance(name, ast.Name) and name.id == "code"
                           and isinstance(name.ctx, (ast.Store, ast.Del)) for name in ast.walk(node))


def test_newworld_finish_publishes_and_returns_the_qualified_code():
    check_newworld_finish(function("run_newworld.py", "main", "finish"))


@pytest.mark.parametrize(("original", "replacement"), [
    ("return code", "return 0"),
    ("code = publish_timing_result(artifact_dir, result, code, label='timing')",
     "code = publish_timing_result(artifact_dir, result, 0, label='timing')"),
])
def test_newworld_rejects_forced_success(original, replacement):
    finish = function("run_newworld.py", "main", "finish")
    target = statement(finish, original)
    finish[finish.index(target)] = ast.parse(replacement).body[0]
    with pytest.raises(AssertionError):
        check_newworld_finish(finish)


def test_ati_scores_the_qualified_result():

    main = function("run_ati_video.py", "main")
    check = statement(main, "qualify_vm(text, profile, args.system, failures, unproven)")
    statement(main[main.index(check) + 1:], "return 0 if not failures else 1")


def test_appleworks_setup_scores_each_shutdown_log():
    main = block(function("run_appleworks_install.py", "main"), ast.Try)
    prepare = block(main, ast.If, "os.environ.get('NS_E2E_APPLEWORKS_PREPARE') == '1'")
    verify = block(main, ast.If, "verify_only")
    inspect = block(verify, ast.If, "os.environ.get('NS_E2E_APPLEWORKS_INSPECT') == '1'")
    for body, label in [(prepare, "AppleWorks setup disk prepared"), (inspect, "AppleWorks folder inspected"),
                        (verify, "AppleWorks 6 launch verified"), (main, "AppleWorks 6.2 installed")]:
        log = statement(body, "log = runner.log_text()")
        statement(body[body.index(log) + 1:], f"return _finish_pass(runner, artifacts, result, {label!r}, log)")


@pytest.mark.parametrize(("filename", "entry", "profile", "qualifier", "clean_disk"), [
    ("run_appleworks_smoke.py", "_run_smoke", "PROFILE == 'newworld-e2e-v0228'",
     "qualify_workload_vm(log, pin=workload_vm_pin(), disk_asks_for_vm=True if source == DEFAULT_DISK.resolve() else None)", False),
    ("run_photoshop_smoke.py", "_run_smoke", PS_PROFILE, "_qualify_vm(log, vmon=coherent_vmon or vmon, source=source)", True),
    ("run_photoshop_smoke.py", "_run_smoke", PS_PROFILE, "_qualify_vm(log, vmon=coherent_vmon or vmon, source=source)", False),
    ("run_newworld_workload.py", "_single_run", None,
     "qualify_workload_vm(log, pin=workload_vm_pin(measured=not shared_slot), disk_asks_for_vm=None)", False),
])
def test_app_policy_checked_before_scored_publication(filename, entry, profile, qualifier, clean_disk):
    body = block(function(filename, entry), ast.Try)
    if clean_disk:
        body = block(body, ast.If, "clean_output is not None")
    publication, = [node for node in body if isinstance(node, ast.With)
                    and ast.unparse(node.items[0].context_expr) == "runner.scored_publication(artifacts, result)"]
    reachable(body, publication)
    prefix = body[:body.index(publication)]
    if profile:
        scored = block(prefix, ast.If, profile)
        expected = f"result['vm'] = {qualifier}"
        check = statement(scored, expected)
        with pytest.raises(AssertionError):
            statement([item for item in scored if item is not check], expected)
    else:
        result, = [node.value for node in prefix if isinstance(node, ast.Assign)
                   and ast.unparse(node.targets[0]) == "result" and isinstance(node.value, ast.Dict)]
        vm, = [v for k, v in zip(result.keys, result.values) if isinstance(k, ast.Constant) and k.value == "vm"]
        assert ast.dump(vm) == ast.dump(ast.parse(qualifier, mode="eval").body)
