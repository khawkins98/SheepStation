"""Strict v2 input and v3 staged RAM probe receipt contracts.

Synthetic parser acceptance proves neither guest execution, final receipt close,
process exit status nor image custody. Extract only from the exact stopped clone
and authenticate process disappearance/Finder/lifecycle separately.
"""
from dataclasses import dataclass
import re

_HEX8 = r"[0-9a-f]{8}"
_NONCE = r"[0-9a-f]{16}"
_DEC = r"(?:0|[1-9][0-9]*)"
_SIGNED = r"(?:0|-?[1-9][0-9]*)"
_INPUT = re.compile(
    rf"RAMINPUTv2 nonce=({_NONCE}) physical=({_HEX8}) bytes=({_DEC}) min_end=({_HEX8})(?:\r\n|\r|\n)"
)
_HEX_FIELDS = {"base", "end", "expected", "observed", "physical", "requested_physical", "min_end"}
_DEC_FIELDS = {"bytes", "written", "checked", "mismatches", "first_bad", "alloc_size", "staged_ticks"}
_ERR_FIELDS = {"input_err", "gestalt_err", "mem_err", "size_err", "free_err"}
_FIELDS = _HEX_FIELDS | _DEC_FIELDS | _ERR_FIELDS | {"nonce", "verdict", "stage"}


@dataclass(frozen=True)
class Contract:
    nonce: str
    physical: int
    bytes: int
    min_end: int

    def __post_init__(self):
        if not isinstance(self.nonce, str) or not re.fullmatch(_NONCE, self.nonce):
            raise ValueError("nonce must be sixteen lowercase hexadecimal characters")
        if any(type(v) is not int for v in (self.physical, self.bytes, self.min_end)):
            raise ValueError("contract sizes must be integers")
        if not 0x01000000 <= self.physical <= 0x40000000 or self.physical & 0xfff:
            raise ValueError("physical capacity outside page-aligned analysis domain")
        if not 0 < self.bytes <= self.physical or self.bytes & 0xfff:
            raise ValueError("allocation must be nonzero page-aligned and within capacity")
        if not 0x3000 <= self.min_end <= self.physical or self.min_end & 0xfff:
            raise ValueError("minimum end must be page-aligned and within capacity")

    def render(self):
        return (f"RAMINPUTv2 nonce={self.nonce} physical={self.physical:08x} "
                f"bytes={self.bytes} min_end={self.min_end:08x}\n")


def parse_input(text):
    if not isinstance(text, str) or len(text) > 255:
        raise ValueError("input is not bounded text")
    match = _INPUT.fullmatch(text)
    if match is None:
        raise ValueError("input is not one exact version-2 contract line")
    return Contract(match[1], int(match[2], 16), int(match[3]), int(match[4], 16))


def parse_receipt(text, contract, expected_hash):
    if not isinstance(contract, Contract):
        raise ValueError("caller must supply the independently prepared contract")
    if not isinstance(expected_hash, str) or not re.fullmatch(_HEX8, expected_hash):
        raise ValueError("caller must supply independently computed eight-hex digest")
    if not isinstance(text, str) or len(text) > 1023 or not re.fullmatch(r"[^\r\n]+(?:\r\n|\r|\n)", text):
        raise ValueError("receipt must be one bounded complete line")
    line = text.rstrip("\r\n")
    if not line.startswith("RAMPROBEv3 "):
        raise ValueError("unrecognized receipt version")
    fields = {}
    for token in line[len("RAMPROBEv3 "):].split(" "):
        key, separator, value = token.partition("=")
        if not separator or not key or not value or key in fields:
            raise ValueError("malformed or duplicate receipt field")
        fields[key] = value
    if fields.keys() != _FIELDS:
        raise ValueError("missing or unrecognized receipt field")
    if fields["nonce"] != contract.nonce:
        raise ValueError("stale or foreign nonce")
    for key in _HEX_FIELDS:
        if not re.fullmatch(_HEX8, fields[key]):
            raise ValueError(f"invalid hexadecimal field {key}")
        fields[key] = int(fields[key], 16)
    for key in _DEC_FIELDS:
        if not re.fullmatch(_DEC, fields[key]):
            raise ValueError(f"invalid decimal field {key}")
        fields[key] = int(fields[key])
        if fields[key] > (0xffffffff if key == "staged_ticks" else 0x40000000):
            raise ValueError(f"decimal field too large {key}")
    for key in _ERR_FIELDS:
        if not re.fullmatch(_SIGNED, fields[key]):
            raise ValueError(f"invalid error field {key}")
        fields[key] = int(fields[key])
    if fields["verdict"] != "PASS" or fields["stage"] != "complete" or any(fields[k] for k in _ERR_FIELDS):
        raise ValueError("probe did not report successful input/Gestalt/allocation/size/free checks")
    if fields["staged_ticks"] < 300:
        raise ValueError("probe did not complete the shared cooperative staging window")
    if (fields["requested_physical"] != contract.physical or fields["physical"] != contract.physical
            or fields["bytes"] != contract.bytes or fields["alloc_size"] != contract.bytes
            or fields["min_end"] != contract.min_end):
        raise ValueError("receipt differs from prepared input contract")
    if (fields["written"] != contract.bytes // 4 or fields["checked"] != contract.bytes // 4
            or fields["mismatches"] or fields["first_bad"]
            or fields["expected"] != int(expected_hash, 16) or fields["observed"] != int(expected_hash, 16)):
        raise ValueError("incomplete or inconsistent integrity witness")
    if (fields["base"] < 0x3000 or fields["base"] % 4
            or fields["end"] != fields["base"] + contract.bytes
            or not contract.min_end < fields["end"] <= contract.physical):
        raise ValueError("allocation does not establish prepared span requirement")
    return fields
