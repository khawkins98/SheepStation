"""Offline receipt checks for Hosted OpenGL guest probes."""

import re


# opengl_abi_probe.c queries the init-only sentinel before creating a
# context. The renderer advertises a different texture limit after creation.
_OPEN = [
    "getmemfragment=0", "findsymbol=0", "guest-query=2048",
    "triangle-metadata=pass agl=1.1 gpu=1 memory=33554432 depth=16 stencil=0 strings=1 lights=8",
]
_CLOSE = ["triangle=pass", "closeconnection=0", "app-exit"]
_RESERVED = {token.partition("=")[0]
             for line in ["app-entry", "entry-word", *_OPEN, *_CLOSE] for token in line.split()}


def check_journal(journal: str, front_buffer: bool = False, grid: bool = False,
                  window_pair: bool = False) -> None:
    if sum((front_buffer, grid, window_pair)) > 1:
        raise ValueError("choose a single Hosted OpenGL probe")
    # Require exactly one ordered app lifecycle. A set of tokens could accept
    # a failed connection followed by a second successful probe.
    lines = journal.splitlines()
    first = 2 + len(_OPEN)
    last = len(lines) - len(_CLOSE)
    if (last < first or lines[0] != "app-entry"
            or not re.fullmatch(r"entry-word=[0-9a-f]{8}", lines[1])
            or lines[2:first] != _OPEN or lines[last:] != _CLOSE or "fail" in journal.lower()):
        raise RuntimeError("failed or incomplete OpenGL probe journal")
    actual = lines[first:last]
    if any(token.partition("=")[0] in _RESERVED for line in actual for token in line.split()):
        raise RuntimeError("duplicate OpenGL lifecycle receipt")
    if window_pair:
        expected = [
            "pair frame=0 port=0 rgb=ffff,0000,0000",
            "pair frame=0 port=1 rgb=0000,ffff,0000",
            "pair frame=1 port=0 rgb=0000,0000,ffff",
            "pair frame=1 port=1 rgb=ffff,ffff,0000",
        ]
        if actual != expected:
            raise RuntimeError(f"invalid window pair receipts: {actual}")
    elif grid:
        expected = [f"grid frame={i} draws=1100 cells=256 bad=0 error=0" for i in range(2)]
        if actual != expected:
            raise RuntimeError(f"invalid texture grid receipts: {actual}")
    else:
        if any(line.split()[:1] in (["pair"], ["grid"]) for line in actual):
            raise RuntimeError("unexpected texture grid or window pair receipts")
        required = ["front-finish=pass"] if front_buffer else [
            "glu-table=pass", "indexed-lighting=pass", "sequential-lighting=pass",
            "texture-inputs=cross-page", "gl-error=0", "buffer-rect=pass",
        ]
        for receipt in required:
            prefix = receipt.partition("=")[0] + "="
            matches = [token for line in actual for token in line.split() if token.startswith(prefix)]
            if matches != [receipt]:
                raise RuntimeError(f"missing or contradictory guest receipt: {receipt}")
        matrices = [line for line in actual if line.startswith("matrix-roundtrip")]
        expected = [] if front_buffer else [
            f"matrix-roundtrip mode={mode} result=pass" for mode in ("1700", "1701", "1702")
        ]
        if matrices != expected:
            raise RuntimeError("invalid matrix round-trip receipts")
