"""Offline receipt checks for Hosted OpenGL guest probes."""


def check_journal(journal: str, front_buffer: bool = False, grid: bool = False,
                  window_pair: bool = False) -> None:
    # Each TestOut starts empty. Require the complete app lifecycle as well as
    # individual pixel checks so a partial run cannot pass on an early sample.
    required = {"triangle-metadata=pass", "lights=8", "triangle=pass", "closeconnection=0"}
    if sum((front_buffer, grid, window_pair)) > 1:
        raise ValueError("choose a single Hosted OpenGL probe")
    # Keep frame and port order. A set of tokens could accept a replay or a
    # swapped pair. Each guest binary emits only its own family of records.
    actual = [line.strip() for line in journal.splitlines()
              if line.split()[:1] in (["pair"], ["grid"])]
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
    elif actual:
        raise RuntimeError("unexpected texture grid or window pair receipts")
    elif front_buffer:
        required.add("front-finish=pass")
    else:
        required.update({"glu-table=pass", "indexed-lighting=pass", "sequential-lighting=pass",
                         "texture-inputs=cross-page", "gl-error=0", "buffer-rect=pass"})
    missing = required.difference(journal.split())
    if missing:
        raise RuntimeError(f"missing guest receipts: {sorted(missing)}")
    for mode in (() if front_buffer or grid or window_pair else ("1700", "1701", "1702")):
        if f"matrix-roundtrip mode={mode} result=pass" not in journal.splitlines():
            raise RuntimeError(f"missing matrix round-trip receipt for mode {mode}")
    if (not journal.startswith("app-entry\n") or not journal.rstrip().endswith("\napp-exit")
            or "fail" in journal.lower()):
        raise RuntimeError("failed or incomplete OpenGL probe journal")
