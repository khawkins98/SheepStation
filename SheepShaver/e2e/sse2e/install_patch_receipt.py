"""Did the emulator's #3245 installer patch report itself applied in the installer boot?

WHY (technical): the emulator patches Mac OS Install's `PSLaunchFile` loop exit at legacy JIT
compile time (`NS_NW_INSTALLER_PSN_FIX`, default on, ppc-installer-psn-fix.hpp) and prints an
`[INSTALL-PSN-FIX] summary boundary=exit ... status=` receipt. The hook matches 17 exact guest
words inside a compile path that is under active change. If it stopped matching, the installer
would still pass almost every gate run: the race it prevents is rare on a loaded host. So a
passing install says nothing about the patch; only the receipt does. WHY (plain): without this
check the fix could silently stop working and the first sign would be a user's install hanging
on "Updating Apple hard disk drivers".

`judge()` is pure: boot log text plus a launch-context dict in, a verdict dict out.

- OK: the exit summary (or, without one, the last ready summary) says `applied` or
  `already-patched`.
- EXPECTED-OFF: the launch explicitly asked for the stock code (runner arm
  NS_E2E_INSTALL_PSN_FIX=0 or emulator env NS_NW_INSTALLER_PSN_FIX=0) and the receipt proves it
  ran off (`status=disabled` and `policy enabled=0 source=env`).
- NOT-APPLICABLE: out of scope (see below). Recorded, never a failure.
- MISSING: no `[INSTALL-PSN-FIX]` line at all: the binary predates the patch.
- NOT-APPLIED: a receipt that does not say applied (signature-not-seen, hook-not-reached,
  guard-refused, page-cut, disabled without an explicit off request, no summary line, or an
  unknown status).
- ARM-MISMATCH: an off arm was requested but the patch reports itself applied, so the run is not
  the stock control it claims to be.

Scope (the check applies only when ALL hold; otherwise NOT-APPLICABLE):
- the log is the INSTALLER boot (callers pass only that log; installed-disk boots never run
  Mac OS Install and legitimately print `signature-not-seen`);
- the runner's guest release is the universal 9.2.2 image (`guestRelease == "922"`; the 9.2.1
  rig and OldWorld media carry a different installer the matcher was never pinned to);
- the JIT is not forced off (`NS_USE_JIT=0` in the launch record or the runner's environment:
  the hook does not run in interpreter lanes);
- the installer reached its launch helper. Mac OS Install's first `PSLaunchFile` call (DFA
  Server, then Drive Setup) is what compiles the patched words, and that happens only after
  Start. Evidence: the copy stage completed, or `[APP]` shows Drive Setup or Apple Software
  Restore frontmost. Before that point the ready summary's `signature-not-seen` is expected.

What a verdict does NOT establish: OK says the patch was compiled in at least once, not that the
race was lost or won, nor that the patched code ran. It counts compiles, not PSLaunchFile calls.
"""
from __future__ import annotations

import re
from typing import Mapping

from sse2e import install_stall

SCHEMA = "install-psn-fix-receipt/1"
OK = "OK"
EXPECTED_OFF = "EXPECTED-OFF"
NOT_APPLICABLE = "NOT-APPLICABLE"
MISSING = "MISSING"
NOT_APPLIED = "NOT-APPLIED"
ARM_MISMATCH = "ARM-MISMATCH"
FAILING = (MISSING, NOT_APPLIED, ARM_MISMATCH)

ISSUE = install_stall.ISSUE_REF
SUPPORTED_GUEST_RELEASE = "922"
# Runner arm forwarded to packaged launches (run_siliconsheep_install.launch_overlays) and the
# emulator switch it becomes.
RUNNER_ARM_ENV = "NS_E2E_INSTALL_PSN_FIX"
EMULATOR_ENV = "NS_NW_INSTALLER_PSN_FIX"
JIT_ENV = "NS_USE_JIT"
# The one opt-out: literal "0" records the verdict but never fails the run. For diagnostic arms
# that boot a non-standard installer on purpose. Any other value, or unset, enforces.
OPT_OUT_ENV = "NS_E2E_INSTALL_PSN_FIX_CHECK"
_CONTEXT_KEYS = (JIT_ENV, EMULATOR_ENV)

_POLICY_RE = re.compile(
    r"\[INSTALL-PSN-FIX\] policy enabled=(?P<enabled>-?\d+) source=(?P<source>[\w-]+)")
_SYSV_RE = re.compile(r"^\[SYSV\] osVersion=0x(?P<v>[0-9a-fA-F]{4})", re.M)


def launch_record(text: str | None) -> dict[str, object]:
    """`profile` and the relevant `env=` keys of a slot `launch` record (ss-slot-boot.sh).

    The record's env= line is the full resolved env the wrapper exported (profile defaults plus
    --setenv overlays). Values with spaces exist (disk paths), so only the named keys, whose
    values never contain spaces, are read.
    """
    if text is None:
        return {"present": False, "profile": None, "env": {}}
    profile = None
    env: dict[str, str] = {}
    for line in text.splitlines():
        if line.startswith("profile="):
            profile = line.partition("=")[2]
        elif line.startswith("env="):
            for key in _CONTEXT_KEYS:
                found = re.findall(rf"(?:^|\s){key}=(\S*)", line[4:])
                if found:
                    env[key] = found[-1]        # env(1) semantics: the last one wins
    return {"present": True, "profile": profile, "env": env}


def build_context(*, guest_release: str | None, copy_stage_outcome: str | None,
                  launch_text: str | None, environ: Mapping[str, str],
                  packaged: bool, runner: str) -> dict[str, object]:
    """Assemble the launch context `judge` reads from structured runner facts.

    `environ` is the runner's own environment. A non-packaged slot launch inherits it, so its
    NS_USE_JIT / NS_NW_INSTALLER_PSN_FIX reach the emulator unless the launch record overrides
    them; the packaged launcher forwards explicit overlays only, which the launch record holds.
    """
    record = launch_record(launch_text)
    effective: dict[str, dict[str, str | None]] = {}
    for key in _CONTEXT_KEYS:
        if key in record["env"]:
            effective[key] = {"value": record["env"][key], "source": "launch-record"}
        elif not packaged and key in environ:
            effective[key] = {"value": environ[key], "source": "runner-environment"}
        else:
            effective[key] = {"value": None, "source": None}
    return {
        "runner": runner,
        "guestRelease": guest_release,
        "packaged": packaged,
        "copyStageOutcome": copy_stage_outcome,
        "launchRecord": record,
        "runnerArm": environ.get(RUNNER_ARM_ENV),
        "emulatorEnv": effective,
        "optOut": environ.get(OPT_OUT_ENV) == "0",
    }


def _policy(text: str) -> dict[str, object] | None:
    found = list(_POLICY_RE.finditer(text))
    if not found:
        return None
    last = found[-1]
    return {"enabled": int(last["enabled"]), "source": last["source"]}


def judge(boot_log_text: str | None, context: Mapping[str, object]) -> dict[str, object]:
    """Return {"verdict", "reasons", "failing", "enforced", ...}. Pure."""
    text = boot_log_text or ""
    facts = install_stall.boot_log_facts(boot_log_text)
    fix = facts["fix"]
    policy = _policy(text)
    sysv = _SYSV_RE.findall(text)
    env = context.get("emulatorEnv") or {}
    jit = (env.get(JIT_ENV) or {}).get("value")
    emulator_switch = (env.get(EMULATOR_ENV) or {}).get("value")
    runner_arm = context.get("runnerArm")
    off_requested = runner_arm == "0" or emulator_switch == "0"
    outcome = context.get("copyStageOutcome")
    handoff = {
        "copyCompleted": outcome == "completed",
        "driveSetupSeen": facts.get("driveSetupSeen"),
        "asrSeen": facts.get("asrSeenBootLog"),
    }
    result: dict[str, object] = {
        "schema": SCHEMA,
        "summarySource": fix["boundary"],      # "exit", "ready" (fallback) or None
        "summary": fix["summary"],
        "status": fix["status"],
        "receiptPresent": fix["present"],
        "policy": policy,
        "systemVersion": sysv[-1] if sysv else None,
        "offRequested": off_requested,
        "handoff": handoff,
        "context": dict(context),
        "reasons": [],
    }
    reasons: list[str] = result["reasons"]

    def done(verdict: str) -> dict[str, object]:
        result["verdict"] = verdict
        result["failing"] = verdict in FAILING
        result["enforced"] = result["failing"] and not context.get("optOut")
        if result["failing"] and context.get("optOut"):
            reasons.append(f"{OPT_OUT_ENV}=0: recorded only, the run is not failed")
        return result

    if boot_log_text is None:
        reasons.append("no installer boot log was retained")
        # Without a log nothing about the patch was measured; the install's own checks own
        # that failure (a passing install always has its log).
        return done(NOT_APPLICABLE)
    if context.get("guestRelease") != SUPPORTED_GUEST_RELEASE:
        reasons.append(f"guest release {context.get('guestRelease')!r} is not the universal "
                       "Mac OS 9.2.2 image the patch is pinned to")
        return done(NOT_APPLICABLE)
    if jit == "0":
        reasons.append(f"{JIT_ENV}=0 ({(env.get(JIT_ENV) or {}).get('source')}): the "
                       "compile hook does not run in interpreter lanes")
        return done(NOT_APPLICABLE)
    if not (handoff["copyCompleted"] or handoff["driveSetupSeen"] is True
            or handoff["asrSeen"] is True):
        reasons.append(f"copy stage outcome {outcome!r} and no Drive Setup or Apple Software "
                       "Restore in [APP]: Mac OS Install never reached its launch helper, so "
                       "the patched code was never compiled")
        return done(NOT_APPLICABLE)

    status = fix["status"]
    where = (f"{fix['boundary']} summary" if fix["boundary"] == "exit" else
             f"{fix['boundary']} summary (no exit summary printed)" if fix["boundary"] else None)
    if off_requested:
        asked = (f"{RUNNER_ARM_ENV}={runner_arm}" if runner_arm == "0"
                 else f"{EMULATOR_ENV}=0 ({(env.get(EMULATOR_ENV) or {}).get('source')})")
        if (status == "disabled" and policy is not None and policy["enabled"] == 0
                and policy["source"] == "env"):
            reasons.append(f"off arm requested ({asked}) and the {where} reports "
                           "status=disabled with policy enabled=0 source=env")
            return done(EXPECTED_OFF)
        if status in install_stall.FIX_APPLIED_STATUSES:
            reasons.append(f"off arm requested ({asked}) but the {where} reports "
                           f"status={status}: the stock arm did not run")
            if runner_arm == "0" and emulator_switch != "0" and context.get("packaged") is False:
                reasons.append(f"{RUNNER_ARM_ENV} is forwarded only to packaged launches; set "
                               f"{EMULATOR_ENV}=0 for a non-packaged run")
            return done(ARM_MISMATCH)
        reasons.append(f"off arm requested ({asked}) but the receipt does not prove it ran off "
                       f"(status={status}, policy={policy})")
        return done(MISSING if not fix["present"] else NOT_APPLIED)
    if not fix["present"]:
        reasons.append("no [INSTALL-PSN-FIX] line in the installer boot log: this emulator "
                       "binary predates the #3245 installer patch")
        return done(MISSING)
    if status is None:
        reasons.append("[INSTALL-PSN-FIX] lines present but no parseable summary status")
        return done(NOT_APPLIED)
    if status in install_stall.FIX_APPLIED_STATUSES:
        reasons.append(f"{where} reports status={status}")
        return done(OK)
    if status == "disabled":
        source = policy["source"] if policy else None
        if source == "default":
            reasons.append("status=disabled with policy source=default: the patch is disabled "
                           "by default, unexpectedly")
        else:
            reasons.append(f"status=disabled (policy source={source}) but no explicit off arm "
                           f"was requested ({RUNNER_ARM_ENV}, {EMULATOR_ENV})")
        return done(NOT_APPLIED)
    if status not in install_stall.FIX_STATUSES:
        reasons.append(f"{where} reports unknown status={status}")
        return done(NOT_APPLIED)
    reasons.append(f"{where} reports status={status}")
    if fix["boundary"] == "ready":
        reasons.append("a ready summary prints at the desktop, before Mac OS Install runs")
    return done(NOT_APPLIED)


def summary(result: Mapping[str, object]) -> str:
    """One stderr line naming the verdict and the facts it used."""
    return (f"INSTALL-PSN-FIX-RECEIPT: {result['verdict']} status={result.get('status')} "
            f"source={result.get('summarySource')} enforced={result.get('enforced')} "
            f"reason={'; '.join(result.get('reasons') or [])}")


def failure(result: Mapping[str, object] | None) -> str | None:
    """The named failure for an enforced failing verdict, else None."""
    if not result or not result.get("enforced"):
        return None
    if result["verdict"] == MISSING and not result.get("receiptPresent"):
        what = "no [INSTALL-PSN-FIX] receipt; the emulator binary predates the patch"
    elif result["verdict"] == ARM_MISMATCH:
        what = f"status={result.get('status')} on an explicit off arm"
    else:
        what = f"status={result.get('status')}"
    return f"installer patch did not apply ({what}); see {ISSUE}"
