#!/usr/bin/env python3
"""External selector for ATI watch merge-pauses (#681, PR #918).

The census holds the authenticated close live and blocks for 120s while this
publishes the manifest. See ss-rage128ps-game-census.py's docstring for the
full precondition list.

For the earlier legacy pixel-ledger barrier, invoke
`ati-watch-select.py --pixel-points <census-log>`. That mode publishes only the
four `x,y` lines needed to observe host-side device writers before the later
authenticated close exists. Its run-local absent-file barrier authenticates
when the coordinates were selected; it does not replace the nonce/hash manifest.

POINT RULE, PRE-REGISTERED. Stated before any trace output was consulted, and
not to be revised in response to admit/reject counts -- tuning coordinates until
rows admit is how an authenticated-looking answer gets manufactured.

The three watched cells in `s_ps_selected_cells[]` ARE the corrupt cells under
investigation: #876 established them, and this run asks only which WRITE to them
is final. Points 0-2 are therefore those cells, decoded through the run's own
live scanout geometry rather than hardcoded:

    x = ((cell - scanout_base) % row_bytes) // 4
    y =  (cell - scanout_base) // row_bytes

Under the observed 0x82008000 / 2560 / 4 that gives (340,80), (350,95) and
(350,210) -- three exact pixel boundaries in the upper-central region, matching
the reported "central icon fragments". Decoding per run means a relocated or
re-moded scanout cannot silently sample clean pixels.

The manifest needs a FOURTH point and only three cells exist. Point 3 is the
pixel immediately right of cell 0, (x+1, y): it samples the adjacent
neighbourhood to test whether the final writer's footprint extends past the
exact watched cell. That is a substantive question about the write's extent, not
a filler coordinate.

REJECTED for this run, deliberately: a far-away negative control as point 3. It
is a good experiment -- a known-clean pixel tracing to the same writer would
make the association suspect -- but `trace_all` requires ALL queries to match, so
a control that never matches would confound admission with its own negative
result. It belongs in its own run, not mixed into this one.

WHAT ROWS UNDER THIS MANIFEST DO AND DO NOT SHOW. They concern the cells
actually under investigation, so unlike the previous arbitrary centre-line rule
they can bear on the final-writer question. They still do not by themselves
establish the PixMap: that needs the independent address-arithmetic check
(corrupt_address == baseAddr + y*rowBytes + x*pixelSize) under the claimed
geometry, per the project's two-method rule.
"""

import re
import subprocess
import sys
import time
from pathlib import Path

TOOLS = Path(__file__).resolve()
CELLS = (0x8203A550, 0x82043B78, 0x8208B978)


def tail_value(text, pattern, last=True):
    found = re.findall(pattern, text)
    if not found:
        return None
    return found[-1] if last else found[0]


def points_from_mode(mode):
    adapter, pixel_format, base, row_bytes, mode_generation, width, height = mode
    width, height = int(width), int(height)
    stride, pixel = int(row_bytes), 4
    scanout = int(base, 16)
    points = []
    for cell in CELLS:
        offset = cell - scanout
        if offset < 0 or offset % pixel:
            raise ValueError(
                f"cell 0x{cell:08x} is not a pixel boundary in this run's "
                f"scanout 0x{scanout:08x}/{stride}")
        py, rem = divmod(offset, stride)
        points.append((rem // pixel, py))
    points.append((points[0][0] + 1, points[0][1]))
    for x, py in points:
        if not (0 <= x < width and 0 <= py < height):
            raise ValueError(f"point {x},{py} outside {width}x{height}")
    return points


def wait_for_barrier(census_log, pattern):
    deadline = time.monotonic() + 900
    while time.monotonic() < deadline:
        if census_log.is_file():
            waiting = tail_value(census_log.read_text(errors="replace"), pattern)
            if waiting:
                return waiting
        time.sleep(0.2)
    return None


def live_mode(census_log):
    census = census_log.read_text(errors="replace")
    run_dir = tail_value(census, r"(\S+/runs/[0-9-]+\.\d+)")
    if not run_dir:
        raise ValueError("no run dir in census log")
    boot_log = Path(run_dir) / "boot.log"
    mode = tail_value(
        boot_log.read_text(errors="replace"),
        r"\[ATI-WATCH-MODE\] adapter=(\S+) pixel_format=(\S+) base=([0-9a-f]+) "
        r"row_bytes=(\d+) mode_generation=([0-9a-f]+) size=(\d+)x(\d+)")
    if not mode:
        raise ValueError("no live ATI watch mode in boot log")
    return Path(run_dir), mode


def publish_pixel_points(census_log):
    waiting = wait_for_barrier(
        census_log,
        r"RAGE128PS_FINDER_PIXEL_POINTS_WAITING screenshot=(\S+) points_file=(\S+)")
    if not waiting:
        print("SELECTOR-FAIL: pixel-points barrier never appeared", flush=True)
        return 1
    screenshot, points_path = Path(waiting[0]), Path(waiting[1])
    try:
        _, mode = live_mode(census_log)
        points = points_from_mode(mode)
    except ValueError as error:
        print(f"SELECTOR-FAIL: {error}", flush=True)
        return 1
    output = Path(points_path)
    tmp = output.with_suffix(output.suffix + ".part")
    tmp.write_text("".join(f"{x},{y}\n" for x, y in points))
    tmp.replace(output)
    print(f"SELECTOR-POINTS-PUBLISHED screenshot={screenshot} points={points}", flush=True)
    return 0


def main():
    if len(sys.argv) == 3 and sys.argv[1] == "--pixel-points":
        return publish_pixel_points(Path(sys.argv[2]))
    census_log = Path(sys.argv[1])
    hash_tool = Path(sys.argv[2])
    nonce = sys.argv[3]

    # 1. Wait for the barrier and learn the screenshot + manifest paths from it.
    waiting = wait_for_barrier(
        census_log,
        r"RAGE128PS_FINDER_WATCH_MANIFEST_WAITING screenshot=(\S+) manifest_file=(\S+)")
    if not waiting:
        print("SELECTOR-FAIL: barrier never appeared", flush=True)
        return 1
    screenshot, manifest_path = Path(waiting[0]), Path(waiting[1])
    print(f"SELECTOR: barrier seen screenshot={screenshot}", flush=True)

    # 2. Read the live values. close_action MUST be the last published one: an
    #    earlier close (this scenario emits more than one) would authenticate the
    #    wrong writer boundary even though every field parses.
    try:
        run_dir, mode = live_mode(census_log)
    except ValueError as error:
        print(f"SELECTOR-FAIL: {error}", flush=True)
        return 1
    boot_log = run_dir / "boot.log"
    boot = boot_log.read_text(errors="replace")
    close_action = tail_value(boot, r"\[ATI-REPAINT-APP\] close-action=(\d+)")
    if not close_action or not mode:
        print(f"SELECTOR-FAIL: close_action={close_action} mode={mode}", flush=True)
        return 1
    adapter, pixel_format, base, row_bytes, mode_generation, width, height = mode
    width, height = int(width), int(height)

    # 3. Hash the exact persisted frame. Anything that repaints it after this
    #    point invalidates the manifest by design (reject-hash).
    digest = subprocess.run(
        [sys.executable, str(hash_tool), str(screenshot)],
        capture_output=True, text=True, check=True).stdout.strip().split()[-1]
    digest = digest.removeprefix("0x")

    # 4. The stated rule (see module docstring). Decode the watched cells through
    #    THIS run's geometry; a hardcoded pixel would silently sample clean
    #    memory if the scanout ever relocates or changes mode.
    try:
        points = points_from_mode(mode)
    except ValueError as error:
        print(f"SELECTOR-FAIL: {error}", flush=True)
        return 1

    lines = [
        f"adapter={adapter}",
        f"run_nonce={int(nonce, 0):x}",
        f"close_action={close_action}",
        f"screenshot={screenshot}",
        f"screenshot_hash_fnv1a64={digest}",
        f"host={width}x{height}",
        f"pixel_format={pixel_format}",
        f"row_bytes={row_bytes}",
        f"scanout_base={base}",
        f"mode_generation={mode_generation}",
    ] + [f"point{i}={x},{py}" for i, (x, py) in enumerate(points)]

    # 5. Publish atomically -- the emulator polls this path and a half-written
    #    file would reject PARSE and burn the barrier.
    tmp = manifest_path.with_suffix(manifest_path.suffix + ".part")
    tmp.write_text("\n".join(lines) + "\n")
    tmp.replace(manifest_path)
    print(f"SELECTOR-PUBLISHED close_action={close_action} hash={digest} "
          f"points={points}", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
