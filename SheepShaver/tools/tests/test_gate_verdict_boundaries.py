#!/usr/bin/env python3
"""Enforce gate-verdict trust boundaries against MCP and guest-agent paths (#163 AC #3).

Gates and verdict helpers in `tools/`, `SheepShaver/tools/`, and `SheepShaver/e2e/`
must never import or invoke the MCP server/bridge or treat cooperative Guest Agent
replies as gate verdicts. The sole guest-originated verdict exception is the
default-off, nonce-bound `[SHEEPSTATION-TESTBENCH]` exit code under `NS_TESTBENCH=1`.
"""
from __future__ import annotations

import ast
import re
import shutil
import sys
import tempfile
import unittest
import warnings
from dataclasses import dataclass
from pathlib import Path

TESTS_DIR = Path(__file__).resolve().parent
TOOLS_DIR = TESTS_DIR.parent
SHEEPSHAVER_DIR = TOOLS_DIR.parent
REPO_ROOT = SHEEPSHAVER_DIR.parent

MCP_MODULE_NAMES = frozenset({
    "mcp",
    "mcp_stdio_bridge",
    "mcp_headless",
    "mcp_guest",
    "run_mcp_live_922",
})
MCP_TOKEN_RE = re.compile(
    r"\bmcp-stdio-bridge\b|\bmcp_stdio_bridge\b|\bmcp-headless\b|\bmcp\.sock\b|\bssmcp_v1_"
)
GUEST_AGENT_SYMBOLS = frozenset({
    "GuestAgentReply",
    "GUEST_AGENT_TRUST",
    "GUEST_AGENT_OUTCOMES",
    "METHOD_GUEST_AGENT_REQUEST",
    "RPC_METHOD_GUEST_AGENT_REQUEST",
    "guest_agent_request",
    "guest_agent_open_app",
    "guest_agent_open_doc",
    "guest_agent_quit",
    "guest_agent_activate",
    "guest_agent_list_finder_windows",
    "guest_agent_get_finder_selection",
    "FinderSelection",
    "FinderSelectionItem",
})
# Diagnostic clients only. Keep the inspector read-only and restrict
# the paired trial to the existing SimpleText setup verb and read.
DIAGNOSTIC_VERBS = {
    "SheepShaver/e2e/sse2e/inspect_ui.py": {"guest_agent_get_finder_selection", "GUEST_AGENT_TRUST"},
    "SheepShaver/tools/diagnostics/finder-observation.py": {
        "guest_agent_get_finder_selection", "guest_agent_open_app",
    },
}

# The one runner that may start the MCP server (#343). MCP acts there and never judges: its client
# method returns nothing, which test_mcp_live_runner_cannot_read_replies checks.
MCP_LIVE_RUNNER = "SheepShaver/e2e/run_mcp_live_922.py"

GUEST_AGENT_SHELL_RE = re.compile(
    r"\bguest_agent_request\b|\bGUEST_AGENT_REQUEST\b|\bMETHOD_GUEST_AGENT_REQUEST\b|"
    r"\[SHEEPSTATION-AGENT\]"
)

# Relative paths under REPO_ROOT that intentionally define the cooperative client
# wrapper / generated RPC schema constants (and still may never import MCP).
RPC_DEFINITION_RELPATHS = frozenset({
    "SheepShaver/e2e/sse2e/rpc.py",
    "SheepShaver/e2e/sse2e/_rpc_schema.py",
})

# Filename hints identifying verdict-scoring helpers and gate drivers.
VERDICT_OR_GATE_RE = re.compile(r"(?:verdict|gate|receipt|eval_verdict)", re.IGNORECASE)


@dataclass(frozen=True)
class BoundaryViolation:
    relpath: str
    rule: str
    detail: str


@dataclass(frozen=True)
class ScanResult:
    files_scanned: tuple[str, ...]
    violations: tuple[BoundaryViolation, ...]


def _is_excluded_rel(rel: str) -> bool:
    parts = Path(rel).parts
    if any(p in ("__pycache__", ".venv", "fixtures", "testdata", "test-data", "experimental") for p in parts):
        return True
    name = parts[-1]
    if name.startswith("test_") or name.endswith("_test.py") or name.endswith("-test.py"):
        return True
    if rel.startswith("tools/public/"):
        return True
    if rel.startswith("SheepShaver/tools/tests/"):
        return True
    if rel.startswith("SheepShaver/tools/guest-tools") or rel.startswith("SheepShaver/tools/unclassic/"):
        return True
    if rel.startswith("SheepShaver/e2e/tests/"):
        return True
    return False


def iter_boundary_files(root: Path) -> list[Path]:
    """Return non-test Python/shell gate runners, verdict helpers, and Make rules."""
    targets: list[Path] = []
    scan_dirs = (
        root / "tools",
        root / "SheepShaver" / "tools",
        root / "SheepShaver" / "e2e",
    )
    for base in scan_dirs:
        if not base.is_dir():
            continue
        for path in sorted(base.rglob("*")):
            if not path.is_file() or path.is_symlink():
                continue
            if path.suffix not in (".py", ".sh"):
                continue
            rel = path.relative_to(root).as_posix()
            if _is_excluded_rel(rel):
                continue
            targets.append(path)
    for rel in ("SheepShaver/Makefile",):
        p = root / rel
        if p.is_file():
            targets.append(p)
    mk_dir = root / "SheepShaver" / "mk"
    if mk_dir.is_dir():
        for p in sorted(mk_dir.glob("*.mk")):
            if p.is_file():
                targets.append(p)
    return targets


def _strip_shell_comments(text: str) -> list[tuple[int, str]]:
    out = []
    for lineno, line in enumerate(text.splitlines(), 1):
        stripped = line.lstrip()
        if stripped.startswith("#"):
            continue
        out.append((lineno, line))
    return out


def _inspect_python_file(path: Path, rel: str) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    text = path.read_text(encoding="utf-8", errors="replace")
    try:
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", SyntaxWarning)
            tree = ast.parse(text, filename=rel)
    except SyntaxError as exc:
        return [BoundaryViolation(rel, "syntax-error", f"cannot parse Python AST: {exc}")]

    is_rpc_def = rel in RPC_DEFINITION_RELPATHS
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                top = alias.name.split(".", 1)[0]
                if top in MCP_MODULE_NAMES and (rel, top) != (MCP_LIVE_RUNNER, "mcp_guest"):
                    violations.append(BoundaryViolation(
                        rel, "mcp-import", f"line {node.lineno}: imports MCP module {alias.name!r}"
                    ))
                if not is_rpc_def and alias.name in GUEST_AGENT_SYMBOLS:
                    violations.append(BoundaryViolation(
                        rel, "guest-agent-import",
                        f"line {node.lineno}: imports guest-agent symbol {alias.name!r}",
                    ))
        elif isinstance(node, ast.ImportFrom):
            mod = node.module or ""
            top = mod.split(".", 1)[0]
            if top in MCP_MODULE_NAMES or any(a.name.split(".", 1)[0] in MCP_MODULE_NAMES for a in node.names):
                violations.append(BoundaryViolation(
                    rel, "mcp-import", f"line {node.lineno}: imports from MCP module {mod!r}"
                ))
            if not is_rpc_def:
                for alias in node.names:
                    if alias.name in GUEST_AGENT_SYMBOLS:
                        violations.append(BoundaryViolation(
                            rel, "guest-agent-import",
                            f"line {node.lineno}: imports guest-agent symbol {alias.name!r}",
                        ))
        elif isinstance(node, ast.Attribute) and not is_rpc_def:
            if node.attr in GUEST_AGENT_SYMBOLS and node.attr not in DIAGNOSTIC_VERBS.get(rel, ()):
                violations.append(BoundaryViolation(
                    rel, "guest-agent-ref",
                    f"line {node.lineno}: accesses guest-agent symbol {node.attr!r}",
                ))
        elif isinstance(node, ast.Name) and not is_rpc_def:
            if node.id in GUEST_AGENT_SYMBOLS:
                violations.append(BoundaryViolation(
                    rel, "guest-agent-ref",
                    f"line {node.lineno}: references guest-agent symbol {node.id!r}",
                ))
        elif isinstance(node, ast.Constant) and isinstance(node.value, str):
            for m in MCP_TOKEN_RE.finditer(node.value):
                violations.append(BoundaryViolation(
                    rel, "mcp-token",
                    f"line {node.lineno}: references MCP binary/socket/token {m.group(0)!r}",
                ))
            if not is_rpc_def and "[SHEEPSTATION-AGENT]" in node.value:
                violations.append(BoundaryViolation(
                    rel, "guest-agent-protocol",
                    f"line {node.lineno}: references '[SHEEPSTATION-AGENT]' outside RPC/agent layer",
                ))
            if not is_rpc_def and VERDICT_OR_GATE_RE.search(path.name) and "guest-cooperative" in node.value:
                violations.append(BoundaryViolation(
                    rel, "guest-agent-verdict",
                    f"line {node.lineno}: verdict/gate helper references 'guest-cooperative'",
                ))

    if rel == "SheepShaver/e2e/sse2e/rpc.py":
        has_verdict_refusal = False
        has_guard_fn = False
        for node in ast.walk(tree):
            if isinstance(node, ast.FunctionDef) and node.name == "as_host_verdict":
                if any(isinstance(sub, ast.Raise) for sub in ast.walk(node)):
                    has_verdict_refusal = True
            elif isinstance(node, ast.FunctionDef) and node.name == "require_host_observed_verdict":
                if any(isinstance(sub, ast.Raise) for sub in ast.walk(node)):
                    has_guard_fn = True
        if not has_verdict_refusal:
            violations.append(BoundaryViolation(
                rel, "missing-verdict-refusal",
                "GuestAgentReply.as_host_verdict() must fail closed with RpcRefusalError",
            ))
        if not has_guard_fn:
            violations.append(BoundaryViolation(
                rel, "missing-verdict-guard",
                "require_host_observed_verdict() must raise RpcRefusalError on cooperative replies",
            ))
    return violations


def _inspect_shell_or_make_file(path: Path, rel: str) -> list[BoundaryViolation]:
    violations: list[BoundaryViolation] = []
    text = path.read_text(encoding="utf-8", errors="replace")
    for lineno, line in _strip_shell_comments(text):
        m = MCP_TOKEN_RE.search(line)
        if m:
            violations.append(BoundaryViolation(
                rel, "mcp-shell-ref",
                f"line {lineno}: references MCP binary/socket/token {m.group(0)!r}",
            ))
        gm = GUEST_AGENT_SHELL_RE.search(line)
        if gm:
            violations.append(BoundaryViolation(
                rel, "guest-agent-shell-ref",
                f"line {lineno}: references guest-agent channel {gm.group(0)!r}",
            ))
    if rel == "SheepShaver/tools/core/ss-slot-boot.sh":
        if "NS_TESTBENCH" not in text or "TESTBENCH_NONCE" not in text:
            violations.append(BoundaryViolation(
                rel, "testbench-nonce-guard-missing",
                "ss-slot-boot.sh must keep NS_TESTBENCH + nonce binding for [TESTBENCH] verdicts",
            ))
    return violations


def check_gate_verdict_boundaries(root: Path) -> ScanResult:
    files = iter_boundary_files(root)
    violations: list[BoundaryViolation] = []
    scanned: list[str] = []
    for path in files:
        rel = path.relative_to(root).as_posix()
        scanned.append(rel)
        if path.suffix == ".py":
            violations.extend(_inspect_python_file(path, rel))
        else:
            violations.extend(_inspect_shell_or_make_file(path, rel))
    return ScanResult(files_scanned=tuple(scanned), violations=tuple(violations))


def _seed_minimal_repo(tmp_root: Path) -> None:
    """Copy real gate/verdict anchor files into a temporary tree for negative controls."""
    needed = (
        "tools/gates.sh",
        "SheepShaver/Makefile",
        "SheepShaver/tools/core/ss-screen-verdict.py",
        "SheepShaver/tools/core/ss-slot-boot.sh",
        "SheepShaver/e2e/run_newworld.py",
        "SheepShaver/e2e/sse2e/rpc.py",
        "SheepShaver/e2e/sse2e/_rpc_schema.py",
    )
    for rel in needed:
        src = REPO_ROOT / rel
        dst = tmp_root / rel
        dst.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(src, dst)


class GateVerdictBoundaryTests(unittest.TestCase):
    def test_live_repo_gate_and_verdict_boundaries_clean(self):
        result = check_gate_verdict_boundaries(REPO_ROOT)
        self.assertGreaterEqual(len(result.files_scanned), 50)
        self.assertIn("tools/gates.sh", result.files_scanned)
        self.assertIn("SheepShaver/tools/core/ss-screen-verdict.py", result.files_scanned)
        self.assertIn("SheepShaver/e2e/run_newworld.py", result.files_scanned)
        self.assertIn("SheepShaver/e2e/sse2e/rpc.py", result.files_scanned)
        self.assertEqual(
            result.violations,
            (),
            "gate/verdict trust boundary violations:\n"
            + "\n".join(f"  {v.relpath} [{v.rule}]: {v.detail}" for v in result.violations),
        )

    def test_negative_control_gate_runner_importing_mcp_fails_loudly(self):
        cases = (
            ("SheepShaver/e2e/run_newworld.py", "import mcp\n", "mcp-import"),
            ("SheepShaver/e2e/run_fake_gate.py", "from mcp_stdio_bridge import Client\n", "mcp-import"),
            ("tools/gates.sh", "\nmcp-stdio-bridge --token test\n", "mcp-shell-ref"),
            ("SheepShaver/Makefile", "\nmcp-test:\n\t./mcp-headless --slot 0\n", "mcp-shell-ref"),
        )
        for rel, injection, expected_rule in cases:
            with self.subTest(rel=rel, expected_rule=expected_rule):
                with tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    _seed_minimal_repo(root)
                    target = root / rel
                    target.parent.mkdir(parents=True, exist_ok=True)
                    prior = target.read_text(encoding="utf-8") if target.exists() else ""
                    target.write_text(prior + "\n" + injection, encoding="utf-8")
                    res = check_gate_verdict_boundaries(root)
                    matching = [v for v in res.violations if v.relpath == rel and v.rule == expected_rule]
                    self.assertTrue(
                        matching,
                        f"negative control {rel} ({expected_rule}) failed to trip: {res.violations}",
                    )

    def test_negative_control_verdict_helper_using_guest_agent_fails_loudly(self):
        cases = (
            ("SheepShaver/e2e/run_newworld.py", "\nclient.guest_agent_get_finder_selection()\n",
             "guest-agent-ref"),
            ("SheepShaver/e2e/sse2e/inspect_ui.py", "\nclient.guest_agent_open_app()\n",
             "guest-agent-ref"),
            (
                "SheepShaver/tools/core/ss-screen-verdict.py",
                "\nfrom sse2e.rpc import GuestAgentReply\n",
                "guest-agent-import",
            ),
            (
                "SheepShaver/e2e/sse2e/eval_verdict.py",
                "\ndef score(client):\n    return client.guest_agent_list_finder_windows().ok\n",
                "guest-agent-ref",
            ),
            (
                "SheepShaver/e2e/run_newworld.py",
                "\ndef bad_check(client):\n    return client.guest_agent_request('open')\n",
                "guest-agent-ref",
            ),
            (
                "tools/gates.sh",
                "\necho '[SHEEPSTATION-AGENT]poll'\n",
                "guest-agent-shell-ref",
            ),
        )
        for rel, injection, expected_rule in cases:
            with self.subTest(rel=rel, expected_rule=expected_rule):
                with tempfile.TemporaryDirectory() as tmp:
                    root = Path(tmp)
                    _seed_minimal_repo(root)
                    target = root / rel
                    target.parent.mkdir(parents=True, exist_ok=True)
                    prior = target.read_text(encoding="utf-8") if target.exists() else ""
                    target.write_text(prior + "\n" + injection, encoding="utf-8")
                    res = check_gate_verdict_boundaries(root)
                    matching = [v for v in res.violations if v.relpath == rel and v.rule == expected_rule]
                    self.assertTrue(
                        matching,
                        f"negative control {rel} ({expected_rule}) failed to trip: {res.violations}",
                    )

    def test_mcp_live_runner_cannot_read_replies(self):
        tree = ast.parse((REPO_ROOT / MCP_LIVE_RUNNER).read_text(encoding="utf-8"))
        client = next(n for n in tree.body if isinstance(n, ast.ClassDef) and n.name == "Mcp")
        returned = [n for n in ast.walk(client) if isinstance(n, ast.Return) and n.value is not None]
        self.assertEqual(returned, [])
        # The client keeps no reply, and the rest of the file uses only what cannot carry one.
        kept = {n.attr for n in ast.walk(client) if isinstance(n, ast.Attribute)
                and isinstance(n.ctx, ast.Store)}
        # `user_input` is the path of the file that simulates the user's touch.
        self.assertEqual(kept, {"drop", "serial", "dropped", "server", "user_input"})
        used = {ast.unparse(n) for part in tree.body if part is not client for n in ast.walk(part)
                if isinstance(n, ast.Attribute) and ast.unparse(n).startswith("mcp.")}
        self.assertLessEqual(used, {"mcp.do", "mcp.close", "mcp.dropped", "mcp.server",
                                    "mcp.drag_until_interrupted",
                                    "mcp.server.poll", "mcp.server.returncode"})

    def test_mcp_live_runner_exception_is_narrow(self):
        for rel, injection, rule in (
            (MCP_LIVE_RUNNER, "import mcp\n", "mcp-import"),
            (MCP_LIVE_RUNNER, "X = 'mcp-stdio-bridge'\n", "mcp-token"),
            (MCP_LIVE_RUNNER, "X = 'mcp-headless'\n", "mcp-token"),
            ("SheepShaver/e2e/run_other_922.py", "import mcp_guest\n", "mcp-import"),
            (MCP_LIVE_RUNNER, "client.guest_agent_open_app()\n", "guest-agent-ref"),
            ("SheepShaver/e2e/run_other_922.py", "from run_mcp_live_922 import Mcp\n", "mcp-import"),
            ("SheepShaver/e2e/run_other_922.py", "X = 'mcp-headless'\n", "mcp-token"),
        ):
            with self.subTest(rel=rel, rule=rule), tempfile.TemporaryDirectory() as tmp:
                target = Path(tmp) / rel
                target.parent.mkdir(parents=True)
                target.write_text(injection, encoding="utf-8")
                found = check_gate_verdict_boundaries(Path(tmp)).violations
                self.assertIn(rule, [v.rule for v in found])

    def test_runtime_cooperative_verdict_guard_positive_and_negative_controls(self):
        e2e_dir = str(SHEEPSHAVER_DIR / "e2e")
        added = False
        if e2e_dir not in sys.path:
            sys.path.insert(0, e2e_dir)
            added = True
        try:
            from sse2e import rpc
            # Positive control: genuine host-observed verdict evidence passes through unchanged.
            host_evidence = {"verdict": "FINDER", "dserr": "clean", "windows": []}
            self.assertIs(rpc.require_host_observed_verdict(host_evidence), host_evidence)

            # Negative controls: cooperative agent replies must always refuse verdict use.
            reply = rpc.GuestAgentReply(
                ok=True,
                trust=rpc.GUEST_AGENT_TRUST,
                nonce="abc",
                outcome="ok",
                os_err=None,
                result={"verb": "open"},
                detail="ok",
            )
            with self.assertRaises(rpc.RpcRefusalError):
                reply.as_host_verdict()
            with self.assertRaises(rpc.RpcRefusalError):
                rpc.require_host_observed_verdict(reply)
            with self.assertRaises(rpc.RpcRefusalError):
                rpc.require_host_observed_verdict({"trust": "guest-cooperative", "ok": True})
        finally:
            if added and e2e_dir in sys.path:
                sys.path.remove(e2e_dir)

    def test_boundary_test_registered_outside_observer_tier_surfaces(self):
        ci_manifest = (SHEEPSHAVER_DIR / "mk" / "test-tools-ci.txt").read_text(encoding="utf-8")
        ci_modules = {
            line.split("#", 1)[0].strip()
            for line in ci_manifest.splitlines()
            if line.split("#", 1)[0].strip()
        }
        self.assertIn("test_gate_verdict_boundaries", ci_modules)
        registry = (REPO_ROOT / "tools" / "observer-tier-surfaces.txt").read_text(encoding="utf-8")
        registry_paths = {
            line.split("#", 1)[0].strip()
            for line in registry.splitlines()
            if line.split("#", 1)[0].strip()
        }
        self.assertNotIn(
            "SheepShaver/tools/tests/test_gate_verdict_boundaries.py",
            registry_paths,
        )


if __name__ == "__main__":
    unittest.main()
