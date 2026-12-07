"""Read and check the emulator's guest Virtual Memory receipts (#1897, #3451).

Since #3451 (maintainer decision 2026-11-28) an unset ``NS_M18_GUEST_VM_OFF`` takes a scoped
default: guest-controlled (StartVM unmodified, the disk's saved setting decides) wherever
Coherent VM-on is admitted -- NewWorld, exact v02.28, Coherent, 128/256/512 MiB -- and the
#1897 hybrid (an ON request declined through StartVM's own vmOffErr exit) everywhere else.
The emulator resolves that once and prints two kinds of receipt:

* ``[VM-STATE] policy=<guest-controlled|hybrid> source=<why> (#1897, #3451)`` from
  ns_architecture_finalize(), on every boot, before the first guest instruction;
* ``[VM-STATE] state=<name> source=<why> (#1897)`` from the StartVM patch, naming the
  state that actually ran (a hybrid policy can still fall back to switched-off or
  forced-zero), and ``[VM-STATE] decision=declined`` when the hybrid declined a VM request.

WHY a shared reader (plain terms): every functional lane used to assert "hybrid, declined".
After #3451 the same lane on the same medium boots VM-on by default. Each lane now accepts
either policy, but only with the in-band witness that policy implies, so a run cannot pass
by matching the wrong state's receipt.

Lane rule (#3451): functional product lanes follow the default and call
:func:`policy_failures`. Timing, A/B, benchmark and observer lanes -- anything compared
against a recorded baseline -- pin :data:`PIN_HYBRID_ENV` so a default flip cannot move
their numbers; they check :func:`policy_failures` with ``expect="hybrid"``.

What this does NOT establish: that VM-on is healthy on a medium (the lane's own outcome
witnesses and DSErr do that), or which policy the default WOULD pick for a launch that did
not print the policy receipt (a pre-#3451 binary fails closed here).
"""
from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path
import re

# The explicit opt-out every timing/A-B/benchmark/observer lane pins (#3451).
PIN_HYBRID_ENV = {"NS_M18_GUEST_VM_OFF": "1"}
PIN_HYBRID_ASSIGNMENT = "NS_M18_GUEST_VM_OFF=1"

GUEST_CONTROLLED = "guest-controlled"
HYBRID = "hybrid"

POLICY_PREFIX = "[VM-STATE] policy="
STATE_PREFIX = "[VM-STATE] state="
DECLINED = "[VM-STATE] decision=declined"
# A guest that actually started VM publishes the VM shadow seam: Coherent Memory declines the
# host shadow (the software TLB follows the guest's tables), Routed Memory installs one.
VM_STARTED = ("[XLATE] VM-SHADOW DECLINED", "[NW-VM-SHADOW] INSTALLED")

_POLICY_RE = re.compile(
    r"^\[VM-STATE\] policy=(?P<policy>[a-z-]+) source=(?P<source>.*?)"
    r"(?: default_here=(?P<default>.*?))? \(#1897, #3451\)\s*$", re.MULTILINE)
# Tolerant of a bare `state=<name>` line (older fixtures); the emulator always adds source.
# The second alternative admits any other trailing text after a complete state name, so a
# `state=forced-zero (failed VM) ...` variant is still read rather than silently skipped -- a
# missed forced-zero would let a failed-VM run pass. `(?![a-z-])` keeps the name whole.
# Keep in step with SheepStation/test/webview/vm-policy.ts (STATE_RE).
_STATE_RE = re.compile(r"^\[VM-STATE\] state=(?P<state>[a-z-]+)(?![a-z-])"
                       r"(?:(?: source=(?P<source>.*?))?(?: \(#1897\))?\s*$|.*$)", re.MULTILINE)
_ARCH_VM_RE = re.compile(r"^\[ARCHITECTURE\] architecture=coherent\b.*?\bvm=(on|off)\b", re.MULTILINE)


@dataclass
class VmEvidence:
    policy: str | None = None
    policy_source: str | None = None
    states: list[tuple[str, str]] = field(default_factory=list)
    declined: bool = False
    vm_started: bool = False
    architecture_vm: str | None = None   # "on"/"off" from a Coherent [ARCHITECTURE] line

    @property
    def state(self) -> str | None:
        return self.states[-1][0] if self.states else None

    @property
    def by_default(self) -> bool:
        return bool(self.policy_source and self.policy_source.startswith("default"))

    def label(self) -> str:
        """A short arm label for verdict lines and result.json."""
        if self.policy == GUEST_CONTROLLED:
            return f"vm-on(guest-controlled{', started' if self.vm_started else ', not started'})"
        if self.policy == HYBRID:
            return f"vm-off(hybrid{', declined' if self.declined else ''})"
        return "vm-unmeasured"

    def to_dict(self) -> dict:
        return {"policy": self.policy, "policySource": self.policy_source, "state": self.state,
                "stateSource": self.states[-1][1] if self.states else None,
                "declined": self.declined, "vmStarted": self.vm_started,
                "architectureVm": self.architecture_vm, "label": self.label()}


def read(log_text: str) -> VmEvidence:
    ev = VmEvidence()
    policies = list(_POLICY_RE.finditer(log_text))
    if policies:
        ev.policy = policies[-1]["policy"]
        ev.policy_source = policies[-1]["source"]
    ev.states = [(m["state"], m["source"]) for m in _STATE_RE.finditer(log_text)]
    ev.declined = DECLINED in log_text
    ev.vm_started = any(w in log_text for w in VM_STARTED)
    arch = list(_ARCH_VM_RE.finditer(log_text))
    if arch:
        ev.architecture_vm = arch[-1].group(1)
    return ev


def policy_failures(log_text: str, *, expect: str | None = None,
                    disk_asks_for_vm: bool | None = None) -> list[str]:
    """FAIL reasons for one boot log; empty means the receipts agree with each other.

    ``expect``: None accepts either policy (functional lanes); "hybrid" or
    "guest-controlled" requires that policy (pinned lanes, explicit arms).
    ``disk_asks_for_vm``: True when the medium's saved setting asks for VM (or has no record):
    a hybrid run must then show the decline and a guest-controlled run must show VM starting.
    False is the inverse (a disk saved with VM off). None checks neither.
    """
    ev = read(log_text)
    fail: list[str] = []
    if any(s == "forced-zero" for s, _ in ev.states):
        fail.append("ran the forced-zero (failed-VM) state")
    if ev.policy is None:
        fail.append(f"missing {POLICY_PREFIX} receipt (pre-#3451 binary or no finalize)")
        return fail
    if expect is not None and ev.policy != expect:
        fail.append(f"policy={ev.policy} source={ev.policy_source}, expected policy={expect}")
    if ev.policy == GUEST_CONTROLLED:
        if ev.state is not None and ev.state != GUEST_CONTROLLED:
            fail.append(f"policy=guest-controlled but state={ev.state}")
        if ev.state is None and disk_asks_for_vm is not None:
            fail.append(f"missing {STATE_PREFIX}guest-controlled")
        if ev.declined:
            fail.append(f"policy=guest-controlled but {DECLINED} was printed")
        if ev.architecture_vm == "off":
            fail.append("policy=guest-controlled but [ARCHITECTURE] vm=off")
        if disk_asks_for_vm is True and not ev.vm_started:
            fail.append("guest-controlled and the disk asks for VM, but no VM-shadow "
                        f"publication receipt ({' / '.join(VM_STARTED)})")
        if disk_asks_for_vm is False and ev.vm_started:
            fail.append("disk saved VM off, but the guest started VM")
    elif ev.policy == HYBRID:
        if ev.state is not None and ev.state == GUEST_CONTROLLED:
            fail.append("policy=hybrid but state=guest-controlled")
        if ev.state is None and disk_asks_for_vm is not None:
            fail.append(f"missing {STATE_PREFIX}hybrid")
        elif ev.state is not None and ev.state != HYBRID:
            fail.append(f"policy=hybrid but state={ev.state} (a hybrid fallback ran)")
        if ev.architecture_vm == "on":
            fail.append("policy=hybrid but [ARCHITECTURE] vm=on")
        if disk_asks_for_vm is True and not ev.declined:
            fail.append(f"missing {DECLINED} (the disk asks for VM)")
        if disk_asks_for_vm is False and ev.declined:
            fail.append("disk saved VM off, but the hybrid declined a VM request")
    else:
        fail.append(f"unknown policy={ev.policy}")
    return fail


_PROFILES_DIR = Path(__file__).resolve().parents[2] / "tools" / "boot-profiles"
_VAR = PIN_HYBRID_ASSIGNMENT.partition("=")[0]


def profile_sets_vm(profile: str, profiles_dir=None) -> bool:
    """True when boot profile ``profile`` (or any profile it INHERITs) names NS_M18_GUEST_VM_OFF
    in ENV= or UNSET=. A measured-run pin must never override a profile's declared VM arm
    (heavy-finder-v0227-vmon sets =0). A deliberately small reader: ss-slot-boot.sh owns full
    profile parsing; this only follows INHERIT and looks for the name. An unreadable profile
    counts as "not set" (the pin then applies, which is the conservative timing choice)."""
    root = Path(profiles_dir) if profiles_dir else _PROFILES_DIR
    seen: set[str] = set()
    name: str | None = profile
    while name and name not in seen:
        seen.add(name)
        try:
            text = (root / f"{name}.profile").read_text()
        except OSError:
            return False
        parent = None
        for line in text.splitlines():
            if line.startswith(("ENV=", "UNSET=")) and re.search(rf"\b{_VAR}\b", line):
                return True
            if line.startswith("INHERIT="):
                parent = line.partition("=")[2].strip().strip("'\"")
        name = parent
    return False
