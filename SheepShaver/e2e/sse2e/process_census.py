"""Fail-closed consumer of the opt-in Process Manager census (schema 1).

These checks validate returned evidence, not the safety of entering a guest trap.
The provider's live VM-on return safety needs a separate retained guest arm.
"""
from __future__ import annotations

from dataclasses import dataclass
import re


class CensusUnmeasured(RuntimeError):
    """Missing or unsafe evidence cannot license navigation, Quit, or shutdown."""


def require(ok: bool, reason: str) -> None:
    if not ok:
        raise CensusUnmeasured(reason)


def integer(value, low=0, high=0xffffffff) -> int:
    require(type(value) is int and low <= value <= high, "invalid census integer")
    return value


def psn(value) -> tuple[int, int]:
    require(isinstance(value, list) and len(value) == 2, "invalid PSN")
    pair = tuple(integer(x) for x in value)
    require(pair[0] != 0 or pair[1] > 2, "reserved PSN")
    return pair


def raw_name(record: dict, limit: int) -> str:
    value = record.get("nameHex")
    require(isinstance(value, str) and bool(re.fullmatch(r"(?:[0-9a-f]{2})+", value))
            and len(value) <= limit * 2, "invalid raw process/app name")
    require(bytes.fromhex(value).decode("mac_roman") == record.get("name"),
            "process/app name disagrees with raw bytes")
    return value


@dataclass(frozen=True)
class Process:
    psn: tuple[int, int]
    name_hex: str
    type_hex: str
    signature_hex: str
    launch_date: int
    volume: int
    parent: int
    file_hex: str

    @classmethod
    def parse(cls, data):
        require(isinstance(data, dict) and isinstance(data.get("appSpec"), dict),
                "missing process identity")
        spec = data["appSpec"]
        for key in ("typeHex", "signatureHex"):
            require(isinstance(data.get(key), str) and
                    bool(re.fullmatch(r"[0-9a-f]{8}", data[key])) and
                    data[key] != "00000000", "invalid process type/signature")
        return cls(psn(data.get("psn")), raw_name(data, 31), data["typeHex"],
                   data["signatureHex"], integer(data.get("launchDate")),
                   integer(spec.get("vRefNum"), -32768, 32767),
                   integer(spec.get("parID")), raw_name(spec, 63))

    def named(self, name: str) -> bool:
        expected = name.encode("mac_roman").hex()
        return self.name_hex == self.file_hex == expected

    def resembles(self, other: Process) -> bool:
        # A relaunched/renamed Photoshop, including a different executable copy,
        # must not turn disappearance of the original PSN into a false exit.
        return (self.signature_hex == other.signature_hex or
                self.name_hex == other.name_hex or self.file_hex == other.file_hex)


@dataclass(frozen=True)
class Census:
    nonce: str
    sequence: int
    begin: int
    end: int
    current: tuple[int, int]
    front: tuple[int, int]
    processes: tuple[Process, ...]

    @classmethod
    def parse(cls, data: dict, nonce: str) -> Census:
        require(isinstance(data, dict) and data.get("nonce") == nonce and
                data.get("backend") == "A" and type(data.get("schemaVersion")) is int
                and data["schemaVersion"] == 1, "snapshot identity/schema mismatch")
        # The typed HLE reader changed the serialized producer label, not this
        # same-request clear-code contract. Accept only the two actual producer
        # labels; retain address/view/readability/value and all census guards.
        error = data.get("dserrCode", {})
        require(isinstance(error, dict) and error.get("address") == "0x00000af0" and
                error.get("source") in ("ReadMacInt16", "typed guest READ2") and
                error.get("view") == "guest-low-memory" and
                error.get("status") == "readable" and error.get("valueHex") == "0000",
                "DSErrCode clear sample unavailable")
        require(data.get("modalActive") is False and
                data.get("frontWindowIsDialogRecord") is False,
                "modal or unmeasured UI at census")
        c = data.get("processCensus")
        require(isinstance(c, dict), "process census missing (provider unavailable)")
        require(c.get("nonce") == nonce and c.get("source") == "ProcessManager" and
                type(c.get("schemaVersion")) is int and c["schemaVersion"] == 1,
                "process census nonce/source/schema mismatch")
        require(c.get("status") == "COMPLETE" and c.get("complete") is True and
                c.get("reason") == "end-of-list", "process census incomplete/unavailable")
        require(integer(c.get("limit")) == 64, "unknown enumeration bound")
        entries = c.get("processes")
        require(isinstance(entries, list) and 0 < len(entries) <= 64,
                "invalid census coverage")
        processes = tuple(Process.parse(p) for p in entries)
        identities = {p.psn for p in processes}
        require(len(identities) == len(processes), "duplicate PSN")
        controls = []
        for key in ("current", "front"):
            control = c.get(key)
            require(isinstance(control, dict) and integer(control.get("err")) == 0,
                    "census positive control failed")
            value = psn(control.get("psn"))
            require(value in identities, "census positive control absent from enumeration")
            controls.append(value)
        enumeration = c.get("enumeration")
        require(isinstance(enumeration, dict), "enumeration receipt missing")
        require(integer(enumeration.get("nextCalls")) == len(processes) + 1 and
                integer(enumeration.get("infoCalls")) == len(processes) and
                integer(enumeration.get("lastInfoErr")) == 0 and
                integer(enumeration.get("terminalErr"), -32768, 32767) == -600 and
                enumeration.get("terminalPSN") == [0, 0] and
                all(type(n) is int for n in enumeration["terminalPSN"]),
                "enumeration lacks complete end-of-list coverage")
        buffer = c.get("guestBuffer")
        require(isinstance(buffer, dict) and buffer.get("mode") == "guest-owned-full",
                "full guest-owned census receipt missing")
        ptr = buffer.get("ptrHex")
        require(isinstance(ptr, str) and bool(re.fullmatch(r"[0-9a-f]{8}", ptr)) and
                int(ptr, 16) != 0 and int(ptr, 16) % 4 == 0 and
                int(ptr, 16) + 240 <= 0x100000000,
                "guest-owned census Ptr invalid")
        queries = len(processes) * 2 + 3  # current, front, N info, N+1 next
        require(integer(buffer.get("size")) == 240 and
                buffer.get("allocationReturned") is True and
                integer(buffer.get("allocationErr"), -32768, 32767) == 0 and
                buffer.get("spanValid") is True and
                integer(buffer.get("queryCalls")) == queries and
                integer(buffer.get("exportChunks")) == queries * 10 and
                buffer.get("guardsValid") is True and
                buffer.get("disposalAttempted") is True and
                buffer.get("disposalReturned") is True and
                integer(buffer.get("disposalErr"), -32768, 32767) == 0 and
                integer(buffer.get("dserrBefore"), 0, 0) == 0 and
                integer(buffer.get("dserrAfter"), 0, 0) == 0,
                "guest-owned census allocation/query/export/disposal/error receipt incomplete")
        begin, end = integer(c.get("ticksBegin")), integer(c.get("ticksEnd"))
        # Within one walk equal ticks are valid. Across requests require an actual
        # advance; modular subtraction permits one uint32 wrap, not regression.
        require(((end - begin) & 0xffffffff) < 0x80000000, "census ticks regressed")
        ticks = integer(data.get("ticks"))
        require(((begin - ticks) & 0xffffffff) < 0x80000000, "UI/census order invalid")
        return cls(nonce, integer(c.get("sequence"), 1, 0xffffffffffffffff),
                   begin, end, *controls, processes)

    def unique(self, name: str) -> Process:
        matches = [p for p in self.processes if p.named(name)]
        require(len(matches) == 1, f"expected one authenticated {name} process")
        return matches[0]

    def after(self, previous: Census) -> None:
        require(self.nonce != previous.nonce and self.sequence > previous.sequence and
                0 < ((self.begin - previous.end) & 0xffffffff) < 0x80000000,
                "census nonce/sequence/ticks did not advance")


class QuitWitness:
    """One bound application instance, one surviving Finder, two post-Quit walks."""

    def __init__(self, safety: Census, photoshop_name: str):
        self.finder = safety.unique("Finder")
        # Require Finder FRONT, not CURRENT. The census executes inside the UI idle
        # service, so GetCurrentProcess names whichever process is running at that
        # service point; background-only apps such as Control Strip Extension
        # routinely hold it (W30, 2026-10-01: complete valid census, Finder front,
        # current=Control Strip Extension). The keyboard routes Cmd-O to the FRONT
        # process, which is the property the next input depends on. Plain terms:
        # requiring "current" refused a healthy desktop at random. `current` stays
        # parsed and must still be a listed process (Census.parse); it is
        # diagnostic here, not a safety property.
        require(safety.front == self.finder.psn,
                "Finder is not front at safety query")
        require(not any(p.named(photoshop_name) for p in safety.processes),
                "Photoshop already running at safety query")
        self.photoshop_name = photoshop_name
        self.previous = safety
        self.photoshop: Process | None = None
        self.absent = 0

    def _advance(self, census: Census) -> None:
        census.after(self.previous)
        require(census.unique("Finder") == self.finder, "Finder identity changed")
        self.previous = census

    def before_quit(self, census: Census) -> None:
        self._advance(census)
        target = census.unique(self.photoshop_name)
        require(target.type_hex == "4150504c", "Photoshop is not an APPL process")
        require(census.front == target.psn, "Photoshop is not front before Quit")
        require(sum(p.resembles(target) for p in census.processes) == 1,
                "ambiguous Photoshop executable identity")
        self.photoshop = target

    def after_quit(self, census: Census) -> bool:
        require(self.photoshop is not None, "pre-Quit identity missing")
        self._advance(census)
        for process in census.processes:
            if process.psn == self.photoshop.psn or process.resembles(self.photoshop):
                require(process == self.photoshop, "Photoshop replacement or PSN reuse")
                self.absent = 0
                return False
        if census.front != self.finder.psn:
            self.absent = 0
            return False
        self.absent += 1
        return self.absent >= 2
