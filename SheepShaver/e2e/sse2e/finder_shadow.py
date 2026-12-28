"""Opt-in Finder memory observation. No input, Apple events or gate verdicts."""
from __future__ import annotations

import json
import re
import time
from dataclasses import dataclass

from . import finder_memory, rpc, session, uidump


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


def observe(guest: session.GuestSession, snap: uidump.Snapshot, *, deadline: float) -> Observation:
    """Read one candidate. Caller must bracket this with matching fresh UI snapshots."""
    start = time.monotonic()
    epoch = guest.epoch
    front = snap.front_window()

    def result(status, selection=None, reason=None):
        return Observation(status, selection, round((time.monotonic() - start) * 1000, 2), reason)

    if (guest.profile != "newworld-native-product-v0228" or snap.raw.get("sysVersion") != "9.2.2"
            or not uidump.qualified_finder_owner(snap) or not snap.nonce or not front
            or not front.visible or not front.active or front.collapsed or front.suspect
            or front.is_dialog or snap.raw.get("modalActive") is not False
            or snap.front_window_is_dialog_record is not False
            or front.title == "Desktop" or front.window_class != "document"):
        return result("unsupported-context")
    ptr = front._d.get("ptr")
    if not isinstance(ptr, str) or not re.fullmatch(r"0x[0-9a-fA-F]{1,8}", ptr):
        return result("invalid-window")

    def read_bound(log):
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
                if peer != guest.lease_identity.emulator_pid:
                    raise session.LifecycleLeaseError("Finder diagnostic RPC peer changed")

                def read(address, length):
                    return client.diagnostic_read(address, length, deadline=deadline)

                # Select the narrower VM-off range only from the leased
                # emulator log. A low guest pointer alone is insufficient.
                declined = re.search(r"^\[VM-STATE\] decision=declined disk-asked-for-VM "
                                     r"\(#1897\)$", log, re.M) is not None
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
        except (OSError, rpc.RpcError):
            return result("unavailable")
        return result("candidate", selection)

    # Lease checks surround the complete read rather than spawning a verifier
    # per word. Refusals of lease or peer identity must escape the fallback.
    observation = guest.runner.action_with_log(read_bound)
    if guest.epoch != epoch:
        raise session.LifecycleLeaseError("Finder observation crossed Restart")
    if time.monotonic() >= deadline:
        return result("timeout")
    return result(observation.status, observation.selection, observation.reason)


class FinderShadow:
    """Compare with the requested name only. The runner owns the outcome."""
    def __init__(self, guest: session.GuestSession):
        self.guest = guest
        self.epoch = guest.epoch

    def sample(self, owner, snap, target: str, *, remaining: float) -> dict:
        if ((owner is not self.guest and owner is not self.guest.runner)
                or self.guest.epoch != self.epoch):
            raise session.LifecycleLeaseError("Finder observer belongs to another run")
        deadline = time.monotonic() + min(2.0, remaining / 2)
        return observe(self.guest, snap, deadline=deadline).summary(target)

    def report(self, record):
        if self.guest.epoch != self.epoch:
            raise session.LifecycleLeaseError("Finder observer belongs to another epoch")
        print("FINDER-SHADOW", json.dumps(dict(record, epoch=self.epoch)), flush=True)
