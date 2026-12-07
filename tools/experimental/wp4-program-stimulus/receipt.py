#!/usr/bin/env python3
"""Prepare nonce input or validate file syntax; no live execution verdict."""
from __future__ import annotations

import argparse
from pathlib import Path
import re

MODES = {"benign": "60000000", "illegal": "00000000", "privileged": "7ce000a6"}
HEX16 = re.compile(r"[0-9a-f]{16}", re.ASCII)
BEFORE = re.compile(
    r"WP4BEFOREv1 nonce=([0-9a-f]{16}) mode=(benign|illegal|privileged) build=([0-9a-f]{16}) "
    r"descriptor=([0-9a-f]{8}) toc=([0-9a-f]{8}) entry=([0-9a-f]{8}) "
    r"pc=([0-9a-f]{8}) word=([0-9a-f]{8}) hi=([0-9a-f]{8}) lo=([0-9a-f]{8}) "
    r"words=([0-9a-f]{8}(?:,[0-9a-f]{8}){5})\r", re.ASCII)
AFTER = re.compile(
    r"WP4AFTERv1 nonce=([0-9a-f]{16}) mode=(benign|illegal|privileged) "
    r"build=([0-9a-f]{16}) returned=([0-9a-f]{8})\r", re.ASCII)


def validate_contract(nonce: str, mode: str, build_id: str | None = None) -> None:
    if not HEX16.fullmatch(nonce) or int(nonce, 16) == 0 or mode not in MODES:
        raise ValueError("expected nonzero sixteen-lowercase-hex nonce and literal mode")
    if build_id is not None and not HEX16.fullmatch(build_id):
        raise ValueError("expected sixteen-lowercase-hex build token")


def render_input(nonce: str, mode: str) -> bytes:
    validate_contract(nonce, mode)
    return f"WP4INPUTv1 nonce={nonce} mode={mode}\r".encode("ascii")


def parse_before(data: bytes, nonce: str, mode: str, build_id: str) -> dict:
    validate_contract(nonce, mode, build_id)
    match = BEFORE.fullmatch(data.decode("ascii"))
    if match is None:
        raise ValueError("malformed BEFORE receipt")
    values = match.groups()
    if values[:3] != (nonce, mode, build_id):
        raise ValueError("BEFORE custody fields disagree")
    descriptor, toc, entry, pc, word, high, low = (int(value, 16) for value in values[3:10])
    expected = f"7c651b78,7c862378,38e06a17,{MODES[mode]},7ce33b78,4e800020"
    if (descriptor < 0x3000 or descriptor > 0xfffffff4 or descriptor & 3 or toc & 3 or
            entry < 0x3000 or entry > 0xffffffe4 or entry & 3 or pc != entry + 12 or
            word != int(MODES[mode], 16) or values[10] != expected or
            f"{high:08x}{low:08x}" != nonce):
        raise ValueError("BEFORE code/nonce identity is inconsistent")
    return {"nonce": nonce, "mode": mode, "build_id": build_id,
            "descriptor": descriptor, "toc": toc, "entry": entry, "pc": pc, "word": word}


def match_ss_cause(data: bytes, nonce: str, mode: str, build_id: str, observed: dict) -> dict:
    """Join actual SS cause fields to this parser's BEFORE code identity.

    Caller must separately authenticate run, app fork/build, medium and receipt
    freshness. This value join proves neither prefix retirement nor a caller
    edge, completed handler, AFTER receipt or healthy application.
    """
    if mode not in ("illegal", "privileged"):
        raise ValueError("SS witness requires one program-exception cause")
    before = parse_before(data, nonce, mode, build_id)
    try:
        if (observed['nonce'] != nonce or observed['cause'] != mode or observed.get('event') != 'cause' or
                observed.get('actual_cause') != mode or observed.get('validated') != '1'):
            raise ValueError('SS cause custody disagrees')
        values = {key: int(observed[key], 16) for key in ('pc', 'opcode', 'msr', 'r5', 'r6', 'r7')}
        if (values['pc'] != before['pc'] or values['opcode'] != before['word'] or
                f"{values['r5']:08x}{values['r6']:08x}" != nonce or values['r7'] != 0x6a17 or
                (mode == 'privileged' and not values['msr'] & 0x4000)):
            raise ValueError('SS actual cause disagrees with BEFORE source')
    except (KeyError, TypeError) as error:
        raise ValueError('missing SS cause fields') from error
    return before


def parse_after(data: bytes, nonce: str, mode: str, build_id: str) -> dict:
    validate_contract(nonce, mode, build_id)
    match = AFTER.fullmatch(data.decode("ascii"))
    if match is None or match.groups()[:3] != (nonce, mode, build_id):
        raise ValueError("malformed or mismatched AFTER receipt")
    # The NanoKernel may emulate the privileged instruction. Preserve the value
    # instead of imposing the bare-metal oracle's unchanged destination result.
    return {"nonce": nonce, "mode": mode, "build_id": build_id,
            "returned": int(match.group(4), 16)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nonce", required=True)
    parser.add_argument("--mode", choices=MODES, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    data = render_input(args.nonce, args.mode)
    with args.output.open("xb") as output:
        output.write(data)
    print(f"Prepared {len(data)} input bytes; nonce freshness and live execution remain caller obligations")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
