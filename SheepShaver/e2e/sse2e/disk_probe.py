"""Host end of the #1012 guest volume probe (`NS_M18_DISK_VOLUME_PROBE_DIR`).

Two acceptance criteria are statements about what MAC OS can see, and neither is
measurable from the host:

  * "the guest sees the host's write" -- reading the image back on the host proves
    the bytes landed, not that the File Manager can reach them. The coherence
    spike measured a guest listing that never showed the host's file and a read
    that returned a *different file's* bytes with err=0.
  * boundary B1 needs a file genuinely open inside Mac OS, on demand.

So the emulator carries a default-OFF channel that runs File Manager calls from
the idle seam, and this is its host side: write `<seq> <verb> [args]` to `cmd`
atomically, wait for the matching `<seq>` line in `ack`.

Every reply body that could not be measured starts with `CANNOT-MEASURE`, which
this module surfaces as an exception rather than an empty listing -- an empty
listing and "the volume is not mounted" are different findings.
"""
from __future__ import annotations

import os
import time
from dataclasses import dataclass
from pathlib import Path


class ProbeUnavailable(RuntimeError):
    """The probe did not answer, or answered CANNOT-MEASURE. Not a product verdict."""


@dataclass(frozen=True)
class ProbeReply:
    seq: int
    verb: str
    body: str

    @property
    def cannot_measure(self) -> bool:
        return self.body.startswith("CANNOT-MEASURE")

    def field(self, name: str) -> str:
        """Value of `name=...` in the reply body, or "" when absent."""
        for token in self.body.split(" "):
            key, sep, value = token.partition("=")
            if sep and key == name:
                return value
        return ""

    def names(self) -> tuple[str, ...]:
        """Root-level names from a `list` reply.

        `names=` is the LAST field and runs to the end of the line, because HFS
        names contain spaces ("Desktop DB"). Reading it with `field()` truncates
        at the first space -- measured, and it made a listing that DID contain
        the host's file read as one that did not.

        Raises if the guest could not measure, because an empty tuple would
        otherwise be indistinguishable from an empty volume.
        """
        if self.cannot_measure:
            raise ProbeUnavailable(f"guest list could not measure: {self.body}")
        marker = "names="
        index = self.body.find(marker)
        if index < 0:
            raise ProbeUnavailable(f"guest list reply carries no names=: {self.body}")
        raw = self.body[index + len(marker):].strip()
        return tuple(part for part in raw.split(",") if part)


class GuestProbe:
    """A sequenced command channel to the guest's File Manager."""

    def __init__(self, directory: Path):
        self.dir = Path(directory)
        self.dir.mkdir(parents=True, exist_ok=True)
        self._seq = 0

    def call(self, verb: str, *args: object, timeout: float = 30.0) -> ProbeReply:
        self._seq += 1
        seq = self._seq
        line = " ".join([str(seq), verb, *[str(a) for a in args]])
        tmp = self.dir / "cmd.tmp"
        tmp.write_text(line + "\n")
        os.replace(tmp, self.dir / "cmd")   # atomic: the guest never reads a half line

        ack = self.dir / "ack"
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            try:
                text = ack.read_text()
            except OSError:
                text = ""
            head = text.strip().split("\n")[0] if text.strip() else ""
            parts = head.split(" ", 2)
            if len(parts) >= 2 and parts[0].isdigit() and int(parts[0]) == seq:
                return ProbeReply(seq=seq, verb=parts[1],
                                  body=parts[2] if len(parts) > 2 else "")
            time.sleep(0.05)
        raise ProbeUnavailable(
            f"the guest probe did not answer '{line}' within {timeout:.0f}s")

    def ping(self, timeout: float = 60.0) -> ProbeReply:
        """Positive control: prove the channel is alive before believing a silence."""
        reply = self.call("ping", timeout=timeout)
        if reply.body != "pong":
            raise ProbeUnavailable(f"probe ping answered {reply.body!r}")
        return reply

    def list_volume(self, drive: int, timeout: float = 30.0) -> ProbeReply:
        return self.call("list", drive, timeout=timeout)

    def stat(self, drive: int, name: str, timeout: float = 30.0) -> ProbeReply:
        return self.call("stat", drive, name, timeout=timeout)

    def hold(self, drive: int, name: str, timeout: float = 30.0) -> ProbeReply:
        return self.call("hold", drive, name, timeout=timeout)

    def write_file(self, drive: int, name: str, payload: bytes,
                   timeout: float = 30.0) -> ProbeReply:
        """Ask the guest File Manager to create/open/write/close one ASCII file.

        The wire protocol is intentionally tokenized, so accept only a bounded
        printable ASCII payload.  Callers must verify both this receipt and the
        host-side ExtFS file: neither alone proves an end-to-end guest write.
        """
        try:
            text = payload.decode("ascii")
        except UnicodeDecodeError as exc:
            raise ValueError("probe write payload must be ASCII") from exc
        if not text or len(text) > 63 or any(ch.isspace() for ch in text):
            raise ValueError("probe write payload must be 1..63 non-whitespace ASCII bytes")
        return self.call("write", drive, name, text, timeout=timeout)

    @staticmethod
    def _fork_target(drive: int, name: str) -> None:
        try:
            raw = name.encode("ascii")
        except (AttributeError, UnicodeEncodeError) as exc:
            raise ValueError("probe target must be an ASCII root name") from exc
        if (type(drive) is not int or not 1 <= drive <= 32767 or not 1 <= len(raw) <= 31
                or any(byte <= 32 or byte > 126 for byte in raw)):
            raise ValueError("probe target must use drive 1..32767 and 1..31 non-whitespace ASCII bytes")
        parts = name.split(":")
        if (len(parts) > 2 or any(not part for part in parts) or parts[-1] in (".", "..")
                or "/" in parts[-1] or "\\" in parts[-1]):
            raise ValueError("probe target must be one root leaf, optionally prefixed by its exact volume name")

    def _fork_call(self, verb: str, *args: object, timeout: float) -> ProbeReply:
        reply = self.call(verb, *args, timeout=timeout)
        if reply.verb != verb:
            raise ProbeUnavailable(f"probe replied with {reply.verb!r}, expected {verb!r}")
        return reply

    def create_file(self, drive: int, name: str, timeout: float = 30.0) -> ProbeReply:
        """Actual PBHCreate at the resolved volume root; does not open a fork."""
        self._fork_target(drive, name)
        return self._fork_call("create", drive, name, timeout=timeout)

    def delete_file(self, drive: int, name: str, timeout: float = 30.0) -> ProbeReply:
        """Actual PBHDelete; its signed result is data, never inferred from absence."""
        self._fork_target(drive, name)
        return self._fork_call("delete", drive, name, timeout=timeout)

    def hold_fork(self, drive: int, name: str, fork: str, timeout: float = 30.0) -> ProbeReply:
        """Open an existing DF/RF in one of two bounded guest-owned slots."""
        self._fork_target(drive, name)
        if fork not in ("df", "rf"):
            raise ValueError("fork must be df or rf")
        return self._fork_call("holdfork", drive, name, fork, timeout=timeout)

    def release_fork(self, fork: str, timeout: float = 30.0) -> ProbeReply:
        """Close only this fork's retained current-generation ref; no supplied refnum."""
        if fork not in ("df", "rf"):
            raise ValueError("fork must be df or rf")
        return self._fork_call("releasefork", fork, timeout=timeout)

    def release(self, timeout: float = 30.0) -> ProbeReply:
        return self.call("release", timeout=timeout)

    def dump_queues(self, tag: str, timeout: float = 30.0) -> ProbeReply:
        return self.call("queues", tag, timeout=timeout)
