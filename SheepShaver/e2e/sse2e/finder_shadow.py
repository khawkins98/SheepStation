"""Advisory Finder memory observation. No input, Apple events or gate verdicts."""
from __future__ import annotations

import json
import re
import sys
import time
from dataclasses import dataclass

from . import finder_memory, rpc, session, uidump, vm_policy


@dataclass(frozen=True)
class Observation:
    status: str
    selection: finder_memory.Selection | None
    elapsed_ms: float
    reason: str | None = None

    def summary(self, target: str) -> dict:
        # Keep guest filenames, IDs, memory and addresses out of runner output.
        record = {"source": "finder-memory", "status": self.status,
                  "elapsed_ms": self.elapsed_ms}
        if self.reason is not None:
            record["reason"] = self.reason
        if self.selection is not None:
            selected = [item for item in self.selection.items if item.selected]
            record.update(items=len(self.selection.items), selected=len(selected),
                          exact_name=len(selected) == 1 and selected[0].name == target)
        return record


def _vm_declined(log: str, current: str, epoch: int, vm_terminal) -> bool | None:
    # Finalization emits policy and architecture once per process. StartVM
    # emits state per boot. A Restart must never inherit an old decline.
    launch = vm_policy.read(log)
    arm = vm_policy.read(current)
    if (session.reset_ack_count(current) or session.powerdown_ack_count(current)
            or len(arm.states) != 1 or arm.state != launch.policy
            or len(re.findall(r"^\[VM-STATE\] policy=", log, re.M)) != 1):
        return None
    if launch.policy == vm_policy.HYBRID and launch.architecture_vm == "off":
        # VM-off pointers are specific to the measured 256 MiB layout.
        # The profile alone does not bind guest RAM. Never infer the size
        # from a private pointer or extrapolate to another memory setting.
        sizes = re.findall(r"^\[NW-TRAMP\] NKSystemInfo@[0-9a-fA-F]+: PhysMem=(\S+)", log, re.M)
        if (set(sizes) == {"10000000"} and not arm.vm_started and re.search(
                r"^\[VM-STATE\] decision=declined disk-asked-for-VM \(#1897\)$", current, re.M)):
            return True
    if (launch.policy == vm_policy.GUEST_CONTROLLED and launch.architecture_vm == "on"
            and not arm.declined):
        if any(current.startswith(marker) or "\n" + marker in current for marker in vm_policy.VM_STARTED):
            return False
        # The VM shadow line can be emitted only once per process. A lane
        # already sampling Gestalt can prove VM presence after Restart via
        # its existing generation-aware parser. Never reuse the first boot.
        if epoch and vm_terminal is not None:
            receipt = vm_terminal(current, expected_generation=epoch)
            if (receipt["status"] == "PASS" and receipt["fields"]["vm_oserr"] == 0
                    and receipt["fields"]["vm_present"] == 1):
                return False
    return None


def observe(guest: session.GuestSession, snap: uidump.Snapshot, *, deadline: float,
            vm_terminal=None) -> Observation:
    """Read one candidate. Caller must bracket this with matching fresh UI snapshots."""
    start = time.monotonic()
    epoch = guest.epoch
    lease = guest.lease_identity
    front = snap.front_window()

    def result(status, selection=None, reason=None):
        return Observation(status, selection, round((time.monotonic() - start) * 1000, 2), reason)

    if (guest.profile != "newworld-native-product-v0228" or snap.raw.get("sysVersion") != "9.2.2"
            or not uidump.qualified_finder_owner(snap) or not snap.nonce or not front
            or type(snap.front_index) is not int or front.index != snap.front_index
            or not front.visible or not front.active or front.collapsed or front.suspect
            or front.is_dialog or snap.raw.get("modalActive") is not False
            or snap.front_window_is_dialog_record is not False
            or front.title == "Desktop" or front.window_class != "document"):
        return result("unsupported-context")
    ptr = front._d.get("ptr")
    if not isinstance(ptr, str) or not re.fullmatch(r"0x[0-9a-fA-F]{1,8}", ptr):
        return result("invalid-window")

    def read_bound(log, current):
        declined = _vm_declined(log, current, epoch, vm_terminal)
        if declined is None:
            return result("unsupported-context", reason="vm-policy")
        # A separate, peer-checked socket keeps a timeout or partial reply from
        # invalidating the input channel. Never replace GuestSession.attach_rpc().
        endpoint = rpc.socket_path_from_log(log)
        remaining = deadline - time.monotonic()
        if endpoint is None or remaining <= 0:
            return result("unavailable")
        try:
            with rpc.RpcClient.connect(endpoint, timeout=remaining) as client:
                try:
                    peer = client.peer_pid()
                except rpc.RpcError as exc:
                    raise session.LifecycleLeaseError("Unverified Finder diagnostic peer") from exc
                if peer != lease.emulator_pid:
                    raise session.LifecycleLeaseError("Finder diagnostic RPC peer changed")

                # A release endpoint can expose the same socket and UI
                # methods. Require a typed zero-byte response on this
                # connection before ever sending a guest address.
                try:
                    client.require_diagnostic_memory(deadline=deadline)
                except rpc.RpcRefusalError:
                    guest.finder_memory_unavailable = lease
                    return result("unavailable", reason="capability-unavailable")

                def read(address, length):
                    return client.diagnostic_read(address, length, deadline=deadline)

                selection = finder_memory.read_selection(read, int(ptr, 16), vm_declined=declined)
        except finder_memory.SelectionUnknown as exc:
            # Only emit fixed categories. Never include a guest value or the
            # text of a transport or decoder exception in a CI transcript.
            reason = {
                "unsupported array size": "size",
                "array header": "header",
                "record changed": "unstable",
                "parent highlight disagreement": "highlight",
                "unsupported or repeated name": "name",
                "name length": "name",
                "catalog identity": "identity",
                "reserved or repeated child ID": "identity",
                "parent backlink": "parent",
                "pointer range": "pointer",
            }.get(str(exc), "structure")
            return result("unrecognized-layout", reason=reason)
        except TimeoutError:
            return result("timeout")
        except rpc.RpcUnavailableError as exc:
            # Method 15 explicitly returned no bytes. The server does not
            # distinguish an unmapped span from a VM guard refusal.
            reason = "memory-refused" if exc.method == rpc.METHOD_READ_MEMORY else None
            return result("unavailable", reason=reason)
        except (OSError, rpc.RpcError):
            return result("unavailable")
        return result("candidate", selection)

    # Lease checks surround the complete read rather than spawning a verifier
    # per word. Refusals of lease or peer identity must escape the fallback.
    observation = guest.action_with_epoch_log(read_bound)
    if guest.epoch != epoch or guest.lease_identity != lease:
        raise session.LifecycleLeaseError("Finder observation crossed Restart")
    if time.monotonic() >= deadline:
        return result("timeout")
    return result(observation.status, observation.selection, observation.reason)


class FinderShadow:
    """Compare with the requested name only. The runner owns the outcome."""
    def __init__(self, guest: session.GuestSession, *, vm_terminal=None):
        self.vm_terminal = vm_terminal
        self.guest = guest
        self.epoch = guest.epoch
        self.lease = guest.lease_identity

    def sample(self, owner, snap, target: str, *, remaining: float) -> dict:
        if ((owner is not self.guest and owner is not self.guest.runner)
                or self.guest.epoch != self.epoch or self.guest.lease_identity != self.lease):
            raise session.LifecycleLeaseError("Finder observer belongs to another run")
        deadline = time.monotonic() + min(2.0, remaining / 2)
        self.guest.verify_snapshot_owner()
        return observe(self.guest, snap, deadline=deadline,
                       vm_terminal=self.vm_terminal).summary(target)

    def report(self, record):
        if self.guest.epoch != self.epoch or self.guest.lease_identity != self.lease:
            raise session.LifecycleLeaseError("Finder observer belongs to another epoch")
        self.guest.verify_snapshot_owner()
        # Keep machine-readable runner stdout intact.
        print("FINDER-SHADOW", json.dumps(dict(record, epoch=self.epoch)), file=sys.stderr, flush=True)
