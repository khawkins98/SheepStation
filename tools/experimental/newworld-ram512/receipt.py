#!/usr/bin/env python3
"""Validate a RAM512Probe receipt against its prepared input token.

This checks the guest's report, not execution or clone custody. The caller must
bind the disk and token to the intended lease and read only after guest shutdown.
"""
import argparse
import json
from pathlib import Path
import re

BYTES = 288 * 1024 * 1024
FIELDS = {"nonce", "verdict", "stage", "bytes", "base", "end", "written", "checked",
          "mismatches", "first_bad", "expected", "observed", "mem_err", "physical"}


def parse(text, nonce, expected_hash):
    if not re.fullmatch(r"[0-9a-f]{16}", nonce):
        raise ValueError("expected nonce must be 16 lowercase hex characters")
    if not re.fullmatch(r"[0-9a-f]{8}", expected_hash):
        raise ValueError("expected digest must be independently computed as eight hex characters")
    lines = text.strip().splitlines()
    if len(lines) != 1 or not lines[0].startswith("RAM512v1 "):
        raise ValueError("expected one complete RAM512v1 receipt")
    fields = {}
    for token in lines[0].split()[1:]:
        key, separator, value = token.partition("=")
        if not separator or key in fields or not value:
            raise ValueError("malformed or duplicate receipt field")
        fields[key] = value
    if fields.keys() != FIELDS:
        raise ValueError("missing or unknown receipt fields")
    if fields["nonce"] != nonce:
        raise ValueError("receipt token does not identify the prepared run")
    for key in ("bytes", "written", "checked", "mismatches", "first_bad"):
        if not re.fullmatch(r"[0-9]+", fields[key]):
            raise ValueError(f"invalid decimal {key}")
        fields[key] = int(fields[key])
    for key in ("base", "end", "expected", "observed", "physical"):
        if not re.fullmatch(r"[0-9a-f]{8}", fields[key]):
            raise ValueError(f"invalid hexadecimal {key}")
        fields[key] = int(fields[key], 16)
    if fields["verdict"] != "PASS" or fields["stage"] != "complete" or fields["mem_err"] != "0":
        raise ValueError("guest probe did not complete successfully")
    if (fields["bytes"] != BYTES or fields["written"] != BYTES // 4
            or fields["checked"] != BYTES // 4 or fields["mismatches"] != 0
            or fields["first_bad"] != 0 or fields["expected"] != fields["observed"]
            or fields["expected"] != int(expected_hash, 16)):
        raise ValueError("incomplete or inconsistent data-integrity witness")
    if (fields["base"] < 0x3000 or fields["base"] % 4
            or fields["end"] != fields["base"] + BYTES
            or not 0x10000000 < fields["end"] <= 0x20000000):
        raise ValueError("allocation does not establish the required RAM range")
    if not 0x10000000 < fields["physical"] <= 0x20000000:
        raise ValueError("guest reports an incompatible physical RAM capacity")
    return fields


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("receipt", type=Path)
    parser.add_argument("--nonce", required=True)
    parser.add_argument("--expected-hash", required=True)
    args = parser.parse_args()
    try:
        fields = parse(args.receipt.read_text(encoding="ascii"), args.nonce, args.expected_hash)
    except (ValueError, OSError) as exc:
        parser.error(str(exc))
    print(json.dumps(fields, indent=2))


if __name__ == "__main__":
    main()
