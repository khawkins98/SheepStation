#!/usr/bin/env python3
"""G96-1 prototype: two Classic Macs side by side; one hangs, the other saves and shuts down.

Tracker #336, gate G96-1 (docs/planning/sheep-os/RELEASE-9.6-MODERN-CLASSIC-CONTINUATION.md 2.1).

What happens, in order:
  1. Two APFS clones (`cp -c`) of one cleanly shut down Mac OS 9.2.2 disk, one per guest, each with
     its own slot, lease, prefs, NVRAM file and RPC discovery file.
  2. Both reach the Finder. The runner proves the two are separate, and that a request sent to A
     changes A only.
  3. Mac A runs a probe application that masks interrupts (MSR[EE]=0) and never returns.
  4. While A stays hung, Mac B types a line in SimpleText, saves it, quits and shuts down from the
     Finder's Special menu, all through emulated keyboard and mouse input.
  5. A is stopped by its exact lease PID and reported as a stopped, hung guest. It is never counted
     as a clean shutdown.
  6. Both stopped images are read offline (never mounted): B holds the document, A does not.
  7. Optional (`--reopen`): both disks cold boot again, side by side, and shut down.

What decides the verdict: emulator state read by the host (CPU state, timer interrupts taken, the
[CLASSIC-WATCH] receipt, process CPU time), the boot logs, console frames and the stopped disk
images. No Guest Agent or MCP reply is used (HOW-WE-WORK "Gate-verdict trust boundaries").

Deliberate limits. This does NOT establish: a security sandbox (both processes run as the same
user), the app's own Spare Mac path, native NVRAM devices (both guests use the legacy per-run NVRAM
file), warm restore, or recovery of unsaved work in the hung Mac. Memory, CPU, launch time and disk
figures are indicative only: they are recorded, never judged.

Verdicts: PASS (exit 0), FAIL (1), UNMEASURED (4: a needed asset, tool or instrument was missing).
`--controls-only` launches nothing and passes only if every bad pairing is refused.
"""
from __future__ import annotations

import argparse
from contextlib import ExitStack, suppress
import ctypes
from dataclasses import asdict, dataclass
import fcntl
import hashlib
import json
import mmap
import os
from pathlib import Path
import re
import secrets
import shutil
import signal
import struct
import subprocess
import sys
import threading
import time
from typing import Any, Callable, Iterable, Mapping, Sequence

HERE = Path(__file__).resolve().parent
SHEEPSHAVER = HERE.parent
TOOLS = SHEEPSHAVER / "tools"
for _p in (HERE, TOOLS, TOOLS / "core", TOOLS / "diagnostics"):
    if str(_p) not in sys.path:
        sys.path.insert(0, str(_p))

import ns_hfs_disk_receipt as hfsplus  # noqa: E402
from sheeplib import assets as sheep_assets, host_load  # noqa: E402
from sheeplib.dumps import dumps_root  # noqa: E402
import watchdog_stack_sampler as wss  # noqa: E402

PROFILE = "newworld-native-product-v0228"
DISK_ASSET = "disk-bench-clean"
SLOT_TIMEOUT_S = 360
READY_TIMEOUT_S = 200.0
ADMISSION_WAIT_S = 60
PROBE_APP = "WatchdogProbe"
# The stock probe masks interrupts for 13 s and recovers. This gate needs a hang that outlasts
# everything B does, so the runner compiles a private copy with one constant changed.
PROBE_STOCK_CALL = "watchdog_ppc_spin_msr_ee_off(13u)"
PROBE_LONG_CALL = "watchdog_ppc_spin_msr_ee_off(3600u)"
HANG_KEY = "7"
HANG_WATCH_MARK = "[CLASSIC-WATCH] hanging=1"
HANG_CLEAR_MARK = "[CLASSIC-WATCH] hanging=0"
DOC_TYPE, DOC_CREATOR = "TEXT", "ttxt"
MSR_EE = 0x8000


class Unmeasured(RuntimeError):
    """A needed asset, tool or instrument is missing: exit 4, never PASS and never FAIL."""


class IsolationRefused(RuntimeError):
    """Two guests would share something that must be private."""


class Terminated(BaseException):
    """A signal asked this run to stop. Not an Exception, so no `suppress(Exception)` hides it."""


# --------------------------------------------------------------------------- pure parts


def require(checks: dict[str, dict[str, Any]], name: str, ok: bool, **detail: Any) -> None:
    """Record one check and stop the run if it failed."""
    checks[name] = {"ok": bool(ok), **detail}
    print(f"  [{'ok' if ok else 'FAIL'}] {name}", flush=True)
    if not ok:
        raise RuntimeError(f"check failed: {name}: {detail}")


@dataclass(frozen=True)
class MacPlan:
    """Everything one guest must own alone."""

    name: str
    image: Path
    discovery: Path
    dump_dir: Path


@dataclass(frozen=True)
class LiveMac:
    """The same facts, read back from a running guest's lease, launch record and socket."""

    name: str
    emu_pid: int
    wrapper_pid: int
    lease: str
    rundir: str
    home: str
    prefs: str
    nvram: str
    image: str
    image_id: tuple[int, int]
    discovery: str
    socket: str
    peer_pid: int


def _file_id(path: Path) -> tuple[int, int]:
    st = os.stat(path)
    return st.st_dev, st.st_ino


def check_plan(source: Path, macs: Sequence[MacPlan]) -> dict[str, Any]:
    """Refuse a launch in which any guest shares a writable image or a control path.

    Compares inodes as well as names: a hard link or symlink is the same writable file under
    another name. The emulator refuses a second writer too, but only on the ATA image and only
    after the launch. This check stops the whole pairing before anything boots.
    """
    if len(macs) < 2:
        raise IsolationRefused("a two-Mac plan needs two Macs")
    source_id = _file_id(source)
    seen: dict[tuple[str, Any], str] = {}
    for mac in macs:
        if mac.image.is_symlink():
            raise IsolationRefused(f"{mac.name}: disk image is a symlink")
        st = os.stat(mac.image)
        if (st.st_dev, st.st_ino) == source_id:
            raise IsolationRefused(f"{mac.name}: disk image is the shared source, not a copy")
        if st.st_nlink != 1:
            raise IsolationRefused(f"{mac.name}: disk image has {st.st_nlink} hard links")
        for kind, value in (
            ("disk image", (st.st_dev, st.st_ino)),
            ("RPC discovery file", os.path.realpath(mac.discovery)),
            ("RPC discovery directory", os.path.realpath(mac.discovery.parent)),
            ("UI dump directory", os.path.realpath(mac.dump_dir)),
        ):
            owner = seen.setdefault((kind, value), mac.name)
            if owner != mac.name:
                raise IsolationRefused(f"{owner} and {mac.name} share one {kind}")
    return {"macs": [m.name for m in macs], "source_id": list(source_id)}


def check_live(macs: Sequence[LiveMac]) -> dict[str, Any]:
    """The running guests must differ in every private fact, and each socket must be its owner's."""
    private = ("emu_pid", "wrapper_pid", "lease", "rundir", "home", "prefs", "nvram", "image",
               "image_id", "discovery", "socket")
    for field_name in private:
        values = [getattr(m, field_name) for m in macs]
        if any(v in ("", 0, None) for v in values):
            raise IsolationRefused(f"missing {field_name}: {values}")
        if len(set(values)) != len(values):
            raise IsolationRefused(f"guests share {field_name}: {values[0]}")
    for mac in macs:
        if mac.peer_pid != mac.emu_pid:
            raise IsolationRefused(
                f"{mac.name}: RPC endpoint belongs to pid {mac.peer_pid}, lease says {mac.emu_pid}")
    return {"distinct": list(private), "peer_pids_match_leases": True}


@dataclass(frozen=True)
class HangSample:
    t: float
    status: str
    pc: int | None
    msr_ee: bool | None
    dec: int | None        # timer interrupts the guest has taken, from [GUEST-CLOCK] dec=
    clock_us: int | None   # host time of that receipt: proves the printer is still running
    ticks: int | None      # recorded, never judged (see assess_hang)
    cpu_s: float


def assess_hang(control: Sequence[HangSample], window: Sequence[HangSample], log: str,
                menu: Mapping[str, bool], *, min_span_s: float = 10.0,
                min_cpu_share: float = 0.5, max_clock_stall_s: float = 5.0) -> dict[str, Any]:
    """Decide HUNG from what the host can see, never from a missing reply.

    Every witness has a control taken with the same instrument just before the fault: the guest was
    taking timer interrupts, and pressing the mouse on a menu title drew a menu. HUNG then needs all
    of: every CPU sample captured with interrupts masked, no timer interrupt taken while the clock
    receipt kept printing, a menu press that draws nothing, a process still burning CPU (a stopped or
    crashed process is not a hang), and the emulator's own [CLASSIC-WATCH] receipt with no later
    all-clear.

    The clock receipt prints once a second. If it stops, the interrupt count of a healthy guest looks
    frozen too, so any stall over `max_clock_stall_s` makes the window UNMEASURED.

    The guest's Ticks counter ($016A) is NOT a witness. On this profile the emulator's 60 Hz host
    thread takes over writing it when the guest stops, so it keeps counting in a dead guest (measured
    2026-12-31: +60 per second for 10 s with MSR[EE]=0 and one PC). It is recorded to show that.
    """
    out: dict[str, Any] = {"verdict": "UNMEASURED", "reasons": []}
    ctl = [s.dec for s in control if s.dec is not None]
    out["control_dec"] = [ctl[0], ctl[-1]] if ctl else []
    if len(ctl) < 2 or ctl[-1] <= ctl[0]:
        out["reasons"].append("no positive control: the guest was not seen taking timer interrupts")
        return out
    if not menu.get("control_changed"):
        out["reasons"].append("no positive control: a menu press drew nothing before the fault")
        return out
    captured = [s for s in window if s.status == "CAPTURED" and s.dec is not None]
    out["samples"], out["captured"] = len(window), len(captured)
    if len(captured) < 3 or len(captured) != len(window):
        out["reasons"].append(f"only {len(captured)} of {len(window)} samples captured")
        return out
    span = window[-1].t - window[0].t
    out["span_s"] = round(span, 2)
    stall, since = 0.0, captured[0]
    for sample in captured[1:]:
        if (sample.clock_us or 0) > (since.clock_us or 0):
            since = sample
        else:
            stall = max(stall, sample.t - since.t)
    out["clock_stall_s"] = round(stall, 2)
    if span < min_span_s or stall > max_clock_stall_s:
        out["reasons"].append(f"window {span:.1f}s is too short, or the clock receipt stopped "
                              f"for {stall:.1f}s")
        return out
    share = (window[-1].cpu_s - window[0].cpu_s) / span
    out.update(dec=sorted({s.dec for s in captured}), cpu_share=round(share, 3),
               pcs=sorted({f"0x{s.pc:08x}" for s in captured if s.pc is not None}),
               masked_samples=sum(s.msr_ee is False for s in captured),
               menu_drawn_while_hung=menu.get("hung_changed"),
               ticks_not_a_witness=[captured[0].ticks, captured[-1].ticks])
    mark = log.rfind(HANG_WATCH_MARK)
    out["classic_watch"] = mark >= 0 and HANG_CLEAR_MARK not in log[mark:]
    if len(out["dec"]) != 1:
        out["reasons"].append("the guest took a timer interrupt")
    if out["masked_samples"] != len(captured):
        out["reasons"].append("interrupts were enabled in at least one sample")
    if menu.get("hung_changed") is not False:
        out["reasons"].append("a menu press changed the screen, or was not tried")
    if share < min_cpu_share:
        out["reasons"].append(f"process used only {share:.2f} of a core")
    if not out["classic_watch"]:
        out["reasons"].append("no standing [CLASSIC-WATCH] hanging=1 receipt")
    out["verdict"] = "NOT_HUNG" if out["reasons"] else "HUNG"
    return out


def classify_stopped(*, hang_verdict: str, exit_code: int | None, signals: Sequence[str],
                     powerdown: bool) -> dict[str, Any]:
    """Name how the hung guest ended. `clean_shutdown` is False on every path by construction."""
    if powerdown:
        kind = "INCONSISTENT_POWERDOWN_FROM_HUNG_GUEST"
    elif hang_verdict != "HUNG":
        kind = "STOPPED_WITHOUT_PROVEN_HANG"
    elif not signals:
        kind = "HUNG_THEN_EXITED_WITHOUT_HOST_SIGNAL"
    elif exit_code is None:
        kind = "HUNG_STILL_RUNNING"
    else:
        kind = "HUNG_STOPPED_BY_HOST"
    return {"classification": kind, "expected": kind == "HUNG_STOPPED_BY_HOST",
            "clean_shutdown": False, "signals": list(signals), "exit_code": exit_code}


def progress_inside_hang(progress: Sequence[Mapping[str, Any]], hang: Sequence[HangSample],
                         *, max_gap_s: float = 8.0) -> dict[str, Any]:
    """Every B step must fall between two A samples, with no sampling gap wide enough to hide a
    recovery."""
    if not progress or len(hang) < 2:
        return {"inside": False, "reason": "no progress steps or no hang samples"}
    times = [s.t for s in hang]
    outside = [p["step"] for p in progress if not times[0] <= p["t"] <= times[-1]]
    gap = max(b - a for a, b in zip(times, times[1:]))
    return {"inside": not outside and gap <= max_gap_s, "outside": outside,
            "largest_sampling_gap_s": round(gap, 2), "steps": [p["step"] for p in progress]}


def resource_map(fork: bytes) -> dict[str, list[int]]:
    """Resource types and IDs in a classic resource fork (Inside Macintosh: More Toolbox)."""
    if not fork:
        return {}
    if len(fork) < 16:
        raise ValueError("resource fork shorter than its header")
    _data, map_at, _dlen, map_len = struct.unpack_from(">4I", fork, 0)
    if map_len < 30 or map_at + map_len > len(fork):
        raise ValueError("resource map lies outside the fork")
    types_at = map_at + struct.unpack_from(">H", fork, map_at + 24)[0]
    count = (struct.unpack_from(">H", fork, types_at)[0] + 1) & 0xFFFF
    found: dict[str, list[int]] = {}
    for i in range(count):
        rtype, n, refs = struct.unpack_from(">4sHH", fork, types_at + 2 + 8 * i)
        found[rtype.decode("mac_roman")] = [
            struct.unpack_from(">h", fork, types_at + refs + 12 * j)[0] for j in range(n + 1)]
    return found


def catalog_changes(before: Iterable[Mapping[str, Any]],
                    after: Iterable[Mapping[str, Any]]) -> dict[str, list[str]]:
    """Files and folders added, removed or resized/moved between two catalogs, by path."""
    def key(item: Mapping[str, Any]) -> tuple[Any, ...]:
        return tuple((f["size"], tuple(map(tuple, f["extents"]))) if f else None
                     for f in (item["dataFork"], item["resourceFork"]))
    old = {i["path"]: key(i) for i in before}
    new = {i["path"]: key(i) for i in after}
    return {"added": sorted(new.keys() - old.keys()),
            "removed": sorted(old.keys() - new.keys()),
            "changed": sorted(p for p in old.keys() & new.keys() if old[p] != new[p])}


def only_the_save_dialog(log: str, app: str, title: str) -> tuple[bool, dict[str, Any]]:
    """B may show one dialog, `app`'s Save. Judge the boot log's [APP] lines on that.

    `saved_line` is the first line where the document window is in front under its saved name. Every
    modal line after it is refused. They are counted by line and not by window, because Mac OS can
    give a later alert the address the Save dialog had. Not covered: an alert that replaced the Save
    dialog before the document came back; the saved file itself is checked offline for that.
    """
    lines = log.splitlines()
    modal = [(i, *m.groups()) for i, line in enumerate(lines)
             if (m := re.search(r"\[APP\] frontApp='([^']*)' modal=1 win=(\S+)", line))]
    saved = next((i for i, line in enumerate(lines) if modal and i > modal[0][0] and re.search(
        rf"\[APP\] frontApp='{re.escape(app)}' modal=0 win=\S+ title='{re.escape(title)}'", line)), None)
    windows = sorted({(front, win) for _i, front, win in modal})
    after = [lines[i] for i, *_ in modal if saved is not None and i > saved]
    return (saved is not None and not after and len(windows) == 1 and windows[0][0] == app,
            {"modals": windows, "saved_line": saved, "after_save": after})


def patch_probe_source(text: str) -> str:
    if text.count(PROBE_STOCK_CALL) != 1:
        raise Unmeasured("the probe source no longer has exactly one 13 s interrupts-off call")
    return text.replace(PROBE_STOCK_CALL, PROBE_LONG_CALL)


def launch_env(text: str) -> dict[str, str]:
    """The `env=` record of a slot launch file as a mapping (values may contain spaces)."""
    line = next((ln[4:] for ln in text.splitlines() if ln.startswith("env=")), "")
    marks = list(re.finditer(r"(?:^| )([A-Za-z_][A-Za-z0-9_]*)=", line))
    return {m[1]: line[m.end():(marks[i + 1].start() if i + 1 < len(marks) else len(line))]
            for i, m in enumerate(marks)}


# --------------------------------------------------------------------------- host instruments


def phys_footprint(pid: int) -> dict[str, int]:
    """Current and peak `phys_footprint`, the figure Activity Monitor calls Memory."""
    ri = host_load._RusageInfoV4()
    rc = host_load._darwin_libs()["proc_pid_rusage"](pid, host_load.RUSAGE_INFO_V4, ctypes.byref(ri))
    if rc != 0:
        raise Unmeasured(f"proc_pid_rusage failed for pid {pid}")
    return {"bytes": int(ri.ri_phys_footprint), "peak_bytes": int(ri.ri_lifetime_max_phys_footprint)}


def apfs_private_bytes(path: Path) -> int:
    """Bytes a clone does not share with any other file (getattrlist ATTR_CMNEXT_PRIVATESIZE)."""
    request = struct.pack("=HHIIIII", 5, 0, 0, 0, 0, 0, 0x8)
    reply = ctypes.create_string_buffer(32)
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.getattrlist(os.fsencode(path), request, reply, ctypes.c_size_t(32), ctypes.c_uint32(0x20)):
        raise Unmeasured(f"getattrlist: {os.strerror(ctypes.get_errno())}")
    return struct.unpack_from("=q", reply, 4)[0]


def cpu_share(pid: int, seconds: float) -> dict[str, float]:
    a = host_load.sample_pid_rusage(pid)
    time.sleep(seconds)
    b = host_load.sample_pid_rusage(pid)
    span = b.monotonic_s - a.monotonic_s
    return {"seconds": round(span, 2), "core_share": round((b.cpu_s - a.cpu_s) / span, 3),
            "ginstructions_per_s": round((b.instructions - a.instructions) / span / 1e9, 3)}


def open_files(pid: int) -> list[str]:
    out = subprocess.run(["lsof", "-nP", "-a", "-p", str(pid), "-Fn"], capture_output=True,
                         text=True, timeout=30, check=False).stdout
    return sorted({ln[1:] for ln in out.splitlines() if ln.startswith("n/")})


def image_openers(path: Path) -> list[int]:
    out = subprocess.run(["lsof", "-t", "--", str(path)], capture_output=True, text=True,
                         timeout=30, check=False).stdout
    return sorted({int(x) for x in out.split()})


def image_lock_held(path: Path) -> bool:
    """True when some process holds an exclusive advisory lock on the image. Released at once."""
    with path.open("rb") as fh:
        try:
            fcntl.flock(fh, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            return True
        fcntl.flock(fh, fcntl.LOCK_UN)
        return False


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as fh:
        while block := fh.read(8 << 20):
            digest.update(block)
    return digest.hexdigest()


def count_bytes(path: Path, needle: bytes) -> int:
    with path.open("rb") as fh, mmap.mmap(fh.fileno(), 0, access=mmap.ACCESS_READ) as view:
        n, at = 0, view.find(needle)
        while at >= 0:
            n, at = n + 1, view.find(needle, at + 1)
        return n


# --------------------------------------------------------------------------- offline disk reading


def read_volume(image: Path) -> dict[str, Any]:
    """Catalog, clean-unmount flag and counters of the main HFS+ volume. Never mounts anything."""
    reader = hfsplus.Reader(image)
    try:
        part, vol, _ = hfsplus.select_volume(reader, hfsplus.parse_apm(reader))
        header = reader.read(vol.vh_sector * 512, 512, "volume header")
        attributes = hfsplus.be32(header, 4)
        return {"partition": part["name"], "inventory": vol.catalog_inventory(),
                "counters": dict(vol.counters), "attributes": f"0x{attributes:08x}",
                "cleanly_unmounted": bool(attributes & 0x100) and not attributes & 0x800}
    finally:
        reader.close()


def read_document(image: Path, name: str) -> dict[str, Any]:
    """Both forks plus type and creator of the one data-bearing file called `name`."""
    reader = hfsplus.Reader(image)
    try:
        _part, vol, _ = hfsplus.select_volume(reader, hfsplus.parse_apm(reader))
        same = [i for i in vol.catalog_inventory() if i["type"] == "file" and i["name"] == name]
        real = [i for i in same if i["dataFork"]["size"] > 0]
        if len(real) != 1:
            raise RuntimeError(f"expected one data-bearing {name!r}, found {[i['path'] for i in same]}")
        item, forks = real[0], {}
        for label in ("dataFork", "resourceFork"):
            fork = item[label]
            if fork["extentCoverage"] != "full":
                raise Unmeasured(f"{label} needs extents-overflow records")
            forks[label] = vol.read_fork(
                hfsplus.Fork(fork["size"], fork["totalBlocks"],
                             [hfsplus.Extent(a, c) for a, c in fork["extents"]]),
                label) if fork["size"] else b""
        raw = item["recordSpan"].raw
        key_len = hfsplus.be16(raw, 0)
        info = 2 + key_len + (key_len & 1) + 48  # HFSPlusCatalogFile.userInfo
        return {"path": item["path"], "same_name_paths": sorted(i["path"] for i in same),
                "type": raw[info:info + 4].decode("mac_roman"),
                "creator": raw[info + 4:info + 8].decode("mac_roman"),
                "data": forks["dataFork"], "resource": forks["resourceFork"]}
    finally:
        reader.close()


# --------------------------------------------------------------------------- probe


def build_probe(work: Path) -> Path:
    """Compile a private copy of the checked-in WatchdogProbe with the long interrupts-off spin."""
    import run_g93_4_watchdog_spike as watchdog
    src, out = work / "probe-src", work / "probe-build"
    shutil.copytree(watchdog.PROBE_SRC_DIR, src)
    out.mkdir()
    code = src / "watchdog_probe.c"
    code.write_text(patch_probe_source(code.read_text(encoding="utf-8")), encoding="utf-8")
    if shutil.which("docker") is None:
        raise Unmeasured("docker is needed to build the hang probe (or pass --probe-bin)")
    toolchain = ("/Retro68-build/toolchain/powerpc-apple-macos/cmake/retroppc.toolchain.cmake")
    done = subprocess.run(
        ["docker", "run", "--rm", "--network", "none", "--platform", "linux/amd64",
         "-v", f"{src}:/src:ro", "-v", f"{out}:/out", watchdog.RETRO68_IMAGE, "sh", "-lc",
         "set -e; cmake -S /src -B /out -DCMAKE_BUILD_TYPE=Release "
         f"-DCMAKE_TOOLCHAIN_FILE={toolchain} && cmake --build /out"],
        capture_output=True, text=True, timeout=240, check=False)
    binary = out / f"{PROBE_APP}.bin"
    if done.returncode != 0 or not binary.is_file():
        raise Unmeasured(f"hang probe did not build: {(done.stderr or done.stdout)[-400:]}")
    return binary


# --------------------------------------------------------------------------- live guests


class HangSampler(threading.Thread):
    """Read A's CPU state on its own RPC connection for as long as B is working."""

    def __init__(self, socket_path: Path, pid: int, boot_log: Path, interval_s: float = 1.0):
        super().__init__(daemon=True)
        from sse2e import rpc
        self._client = rpc.RpcClient.connect(socket_path, timeout=10.0)
        self._pid, self._boot_log, self._interval = pid, boot_log, interval_s
        self._halt = threading.Event()
        self.samples: list[HangSample] = []
        self.error: str | None = None

    def take(self) -> HangSample:
        from sse2e import guest_clock
        cpu = wss.sample_cpu_state(self._client)
        clock = guest_clock.parse_samples(self._boot_log.read_text(encoding="utf-8", errors="replace"))
        last = clock[-1] if clock else None
        view = cpu.emulator_ticks
        ok = cpu.status == "CAPTURED" and view.consistent and view.first_ok
        sample = HangSample(time.monotonic(), cpu.status, cpu.pc, cpu.msr_ee,
                            last.dec if last else None, last.host_us if last else None,
                            view.first if ok else None,
                            host_load.sample_pid_rusage(self._pid).cpu_s)
        self.samples.append(sample)
        return sample

    def run(self) -> None:
        while not self._halt.is_set():
            try:
                self.take()
            except Exception as exc:  # recorded and judged: a dead sampler is not a hang
                self.error = f"{type(exc).__name__}: {exc}"
                return
            self._halt.wait(self._interval)

    def stop(self) -> None:
        self._halt.set()
        if self.is_alive():
            self.join(timeout=15.0)
        with suppress(Exception):
            self._client.close()


def admit_second_guest(work: Path, stack: ExitStack) -> str:
    """Take a second place in the shared boot pool, so the host counts both of this run's guests.

    The outer `ns-host-lease shared` holds one place and the slot launcher adds none of its own
    under it. Without this, two emulators would count as one against NS_BOOT_SHARED_MAX.

    The wait is short on purpose. If an exclusive gate is queued, it goes first, and it is itself
    waiting for the place this run already holds: waiting longer would only block both.
    """
    from sse2e import session
    status = work / "second-admission"
    holder = subprocess.Popen(
        [sys.executable, "-I", "-S", str(TOOLS / "core" / "ns_flock.py"), "hold-for-parent",
         "--root", str(session.HOST_EXCLUSIVE_ROOT), "--mode", "shared",
         "--cap", os.environ.get("NS_BOOT_SHARED_MAX", "6"), "--parent-pid", str(os.getpid()),
         "--status-file", str(status), "--purpose", "g96-1 second guest", "--wait", str(ADMISSION_WAIT_S)])
    stack.callback(lambda: (holder.terminate(), holder.wait(timeout=10)))
    deadline = time.monotonic() + ADMISSION_WAIT_S + 5.0
    while time.monotonic() < deadline and holder.poll() is None:
        if status.is_file() and status.read_text().startswith("acquired"):
            return "acquired"
        time.sleep(0.2)
    raise Unmeasured(f"no second place in the shared boot pool within {ADMISSION_WAIT_S} s: the pool is "
                     "full, or an exclusive gate is queued and goes first. Run this again later")


def menu_press_draws(console: Any, artifacts: Path, stem: str) -> bool:
    """Press the mouse on the File menu title and report whether a menu appeared below it."""
    from PIL import Image, ImageChops
    shots = []
    for name in ("before", "pressed"):
        if name == "pressed":
            console.move(52, 10, settle=2.0)
            console.mouse_down()
            time.sleep(0.8)
        path = artifacts / f"{stem}-{name}.png"
        console.capture(str(path))
        with Image.open(path) as image:
            # Below the menu bar only: the clock in the menu bar changes by itself.
            shots.append(image.convert("RGB").crop((36, 22, 160, 60)))
    console.mouse_up()
    time.sleep(0.5)
    return ImageChops.difference(*shots).getbbox() is not None


def require_finder_picture(frame: Path, document: str) -> dict[str, str]:
    """B's last frame must show the Finder and the file B just saved, which no other Mac has.

    `ss-screen-verdict.py` decides from the boot log and never looks at this picture. OCR may only
    confirm (sse2e/ocr.py): a picture it cannot read that way is UNMEASURED, never a guest FAIL.
    """
    from sse2e import ocr
    seen = {}
    for what, region, text in (("Finder's Special menu", (30, 1, 320, 20), "Special"),
                               ("the saved document's icon", (8, 45, 425, 250), document)):
        try:
            reading = ocr.confirm_region_text(frame, region, text)
        except ocr.OcrUnmeasured as exc:
            raise Unmeasured(f"{frame.name}: {exc}") from exc
        if not reading:
            raise Unmeasured(f"{frame.name}: could not read {what} in the picture "
                             f"(OCR saw {reading.result.text!r})")
        seen[what] = reading.result.text
    return seen


def capture_times(console: Any, artifacts: Path, count: int = 5) -> list[float]:
    """Seconds taken by each of `count` console captures. Indicative only; -1.0 is a timeout."""
    out = []
    for _ in range(count):
        began = time.monotonic()
        try:
            console.capture(str(artifacts / "B-capture-timing.png"))
            out.append(round(time.monotonic() - began, 3))
        except TimeoutError:
            out.append(-1.0)
    return out


def start_mac(plan: MacPlan, stack: ExitStack, extra: Mapping[str, str], *,
              scored: bool) -> tuple[Any, float]:
    """Launch one guest on its own slot. Returns the session and its launch time; see await_finder.

    `scored` pins the boot log for a guest whose shutdown is judged. A guest that will be stopped
    on purpose is not scored: its non-zero exit is expected and classified separately.
    """
    from sse2e import native_nvram, session
    label = f"g96-1-{plan.name.lower()}-{secrets.token_hex(3)}"

    def runner(*args: Any, **kwargs: Any) -> Any:
        made = session.SlotRunner(*args, **kwargs)
        made.label = label
        if scored:
            made.scored_log_files = stack
        return made

    guest = session.GuestSession(
        plan.image, plan.dump_dir, profile=PROFILE, runner_factory=runner,
        native=native_nvram.launch_inputs("off"),
        extra_env={
            "NS_M18_2337_CPU_SNAPSHOT": "1", "NS_UI_AUTH": "1", "NS_UI_FOREGROUND_SNAPSHOT": "1",
            # The emulator's default discovery file is `rpc_socket` in the working directory, and
            # each launch unlinks it first. Two slots share a working directory, so name it.
            "NS_RPC_DISCOVERY_FILE": str(plan.discovery), **extra,
        },
        foreground_qualified=True, finder_shadow=False, timeout=SLOT_TIMEOUT_S,
        console_transport="rpc",
        emulator_args=("--mousebus", "adb", "--noclipboard", "true"),
    )
    stack.callback(guest.close)
    began = time.monotonic()
    guest.start()
    return guest, began


def await_finder(name: str, guest: Any, began: float) -> float:
    """Wait for the Finder; returns seconds since launch (an upper bound if called late)."""
    from sse2e import drive, rpc
    if not drive._await_ready(guest.runner, READY_TIMEOUT_S):
        raise RuntimeError(f"{name}: Finder [READY] did not arrive")
    seconds = round(time.monotonic() - began, 2)
    if rpc.socket_path_from_log(guest.log_text()) is None:
        raise RuntimeError(f"{name}: boot log has no RPC endpoint")
    return seconds


def live_facts(plan: MacPlan, guest: Any) -> LiveMac:
    from sse2e import rpc
    lease = guest.lease_identity
    launch = (lease.run_dir / "launch").read_text(encoding="utf-8", errors="replace")
    env = launch_env(launch)
    prefs = next((ln[6:] for ln in launch.splitlines() if ln.startswith("prefs=")), "")
    socket_path = rpc.socket_path_from_log(guest.log_text())
    with rpc.RpcClient.connect(socket_path, timeout=10.0) as client:
        peer = client.peer_pid()
    published = plan.discovery.read_text(encoding="utf-8").strip()
    if str(socket_path) not in published:
        raise IsolationRefused(f"{plan.name}: discovery file names {published!r}, not its own socket")
    image = Path(env.get("NS_M18_DISK_ISO") or env.get("NS_M18_ATA_IMAGE") or "")
    if _file_id(image) != _file_id(plan.image):
        raise IsolationRefused(f"{plan.name}: launch record names another disk image")
    return LiveMac(plan.name, lease.emulator_pid, lease.wrapper_pid, str(lease.lease_path),
                   lease.rundir_text, env.get("HOME", ""), prefs,
                   str(Path(env.get("HOME", "/nonexistent")) / ".sheepshaver_nvram"),
                   str(image.resolve()), _file_id(image), env.get("NS_RPC_DISCOVERY_FILE", ""),
                   str(socket_path), peer)


def check_routing(guests: Mapping[str, Any], sockets: Mapping[str, Path],
                  pids: Mapping[str, int]) -> dict[str, Any]:
    """Send each guest one harmless request and prove that only that guest logged it.

    The request sets the CPU speed to 100 percent, which is already the default; the emulator prints
    one line per request. Before sending, the kernel's peer PID must match the guest's lease, so a
    request aimed at A through B's socket is refused on this side and never sent.
    """
    from sse2e import _rpc_schema, rpc

    def seen() -> dict[str, int]:
        return {n: g.log_text().count("[RPC] cpu_speed ") for n, g in guests.items()}

    def send(name: str, socket_path: Path) -> None:
        with rpc.RpcClient.connect(socket_path, timeout=10.0) as client:
            peer = client.peer_pid()
            if peer != pids[name]:
                raise IsolationRefused(f"request for {name} would reach pid {peer}, not {pids[name]}")
            client.invoke_int32(_rpc_schema.METHOD_SET_CPU_SPEED, 100)

    names = list(guests)
    out: dict[str, Any] = {"deliveries": [], "misaddressed": []}
    for name in names:
        before = seen()
        send(name, sockets[name])
        time.sleep(0.5)
        delta = {n: seen()[n] - before[n] for n in names}
        out["deliveries"].append({"to": name, "log_lines": delta})
        if delta != {n: int(n == name) for n in names}:
            raise IsolationRefused(f"request for {name} was logged as {delta}")
    before = seen()
    for name, other in (names, names[::-1]):
        try:
            send(name, sockets[other])
        except IsolationRefused as exc:
            out["misaddressed"].append(str(exc))
        else:
            raise RuntimeError(f"negative control failed: {name}'s request went out on {other}'s socket")
    if seen() != before:
        raise IsolationRefused("a refused request still reached a guest")
    return out


def stop_hung(guest: Any, *, term_wait_s: float = 15.0) -> dict[str, Any]:
    """Stop exactly the leased emulator PID: SIGTERM first, SIGKILL only if it is still there."""
    pid = guest.lease_identity.emulator_pid
    signals: list[str] = []
    began = time.monotonic()

    def gone(limit: float) -> bool:
        deadline = time.monotonic() + limit
        while time.monotonic() < deadline:
            try:
                os.kill(pid, 0)
            except ProcessLookupError:
                return True
            time.sleep(0.1)
        return False

    for sig, limit in ((signal.SIGTERM, term_wait_s), (signal.SIGKILL, 10.0)):
        guest.verify()  # the lease must still name this live PID before every signal
        os.kill(pid, sig)
        signals.append(sig.name)
        if gone(limit):
            break
    took = time.monotonic() - began
    code: int | None = None
    with suppress(Exception):
        code = guest.runner.wait(30.0)
    if code is None and guest.runner.proc is not None:
        code = guest.runner.proc.poll()
    return {"pid": pid, "signals": signals, "seconds": round(took, 2), "exit_code": code}


# --------------------------------------------------------------------------- the run


def run_controls(work: Path) -> dict[str, Any]:
    """Launch-free negative controls: each bad pairing must be refused, the good one accepted."""
    work.mkdir(parents=True, exist_ok=True)
    source = work / "source.dsk"
    source.write_bytes(b"\0" * 4096)
    plans = []
    for name in ("A", "B"):
        (work / name).mkdir()
        shutil.copyfile(source, work / name / "system.dsk")
        plans.append(MacPlan(name, work / name / "system.dsk", work / name / "rpc" / "endpoint",
                             work / name / "ui"))
    a, b = plans
    alias, soft = work / "alias.dsk", work / "soft.dsk"
    soft.symlink_to(a.image)
    # Each entry names the refusal it must produce: a control that is refused for some other reason
    # has not tested its own rule.
    bad = {
        "one writable image for both": (MacPlan("B", a.image, b.discovery, b.dump_dir),
                                        "A and B share one disk image"),
        "hard link to the other image": (MacPlan("B", alias, b.discovery, b.dump_dir), "2 hard links"),
        "symlink to the other image": (MacPlan("B", soft, b.discovery, b.dump_dir), "is a symlink"),
        "the source disk itself": (MacPlan("B", source, b.discovery, b.dump_dir), "is the shared source"),
        "one RPC discovery file": (MacPlan("B", b.image, a.discovery, b.dump_dir),
                                   "share one RPC discovery file"),
        "one RPC discovery directory": (
            MacPlan("B", b.image, a.discovery.with_name("other"), b.dump_dir),
            "share one RPC discovery directory"),
        "one UI dump directory": (MacPlan("B", b.image, b.discovery, a.dump_dir),
                                  "share one UI dump directory"),
    }
    refusals: dict[str, str] = {}
    for label, (other, expected) in bad.items():
        if other.image == alias:
            os.link(a.image, alias)
        try:
            check_plan(source, (a, other))
        except IsolationRefused as exc:
            if expected not in str(exc):
                raise RuntimeError(f"control {label!r} was refused for another reason: {exc}") from exc
            refusals[label] = str(exc)
        else:
            raise RuntimeError(f"negative control failed: accepted {label}")
        finally:
            alias.unlink(missing_ok=True)
    return {"refused": refusals, "accepted": check_plan(source, plans)["macs"]}


def run_live(args: argparse.Namespace, artifacts: Path, result: dict[str, Any]) -> None:
    import run_apps_922 as apps
    import run_g93_4_watchdog_spike as watchdog
    import run_g93_5_depot_spike as depot
    from sse2e import (failure_bundle, fast_path, finder as finder_ui, guest_software_update as gsu,
                       guards, observe, rpc, session, system_alert, uidump, vm_policy)
    from sse2e.driver import UiDriver

    checks: dict[str, dict[str, Any]] = result["checks"]
    numbers: dict[str, Any] = result["indicative"]

    def check(name: str, ok: bool, **detail: Any) -> None:
        require(checks, name, ok, **detail)

    if args.system is None:
        resolved = sheep_assets.resolve(DISK_ASSET)
        if not resolved.ok:
            raise Unmeasured(f"missing asset {DISK_ASSET}: {resolved.describe_remedy()}")
        source = resolved.path.resolve()
    else:
        source = args.system.resolve(strict=True)
    work = args.work or artifacts / "work"
    work.mkdir(parents=True)
    result["work"] = str(work)
    source_sha = sha256(source)
    base = read_volume(source)
    result["medium"] = {"path": str(source), "sha256": source_sha,
                        "cleanly_unmounted": base["cleanly_unmounted"]}
    check("source disk was shut down cleanly", base["cleanly_unmounted"], attributes=base["attributes"])

    probe = args.probe_bin.resolve(strict=True) if args.probe_bin else build_probe(work)
    result["probe_sha256"] = sha256(probe)
    plans = []
    for name in ("A", "B"):
        home = work / name
        (home / "rpc").mkdir(parents=True)
        plans.append(MacPlan(name, home / "system.dsk", home / "rpc" / "endpoint", home / "ui"))
        began = time.monotonic()
        session.clone_disk(source, plans[-1].image, allow_full_copy=False)
        numbers.setdefault("clone_s", {})[name] = round(time.monotonic() - began, 3)
        # A scheduled Software Update makes 9.2.2 abandon Shut Down (#3011); same edit on both.
        gsu.apply_off(plans[-1].image, source=source)
    plan_a, plan_b = plans
    b_disk_before = sha256(plan_b.image)
    testout = watchdog.build_testout_disk(work / "A", probe)
    check("launch plan keeps every writable file and control path private", True,
          **check_plan(source, plans))
    nonce = f"G96-1 line {secrets.token_hex(6)} saved while the other Mac hung"
    result["nonce"] = nonce

    with ExitStack() as stack:
        result["second_admission"] = admit_second_guest(work, stack)
        # The two boots overlap, and A's hang probe is opened while B is still starting. Each guest
        # has SLOT_TIMEOUT_S in all, and on a loaded host B's work alone used most of it.
        guest_a, a_started = start_mac(plan_a, stack, {
            "NS_M18_DISK_CLASSIC": "1", "NS_M18_DISK_CLASSIC_IMAGE": str(testout),
            "NS_M18_DISK_CLASSIC_DELAY": "2"}, scored=False)
        guest_b, b_started = start_mac(plan_b, stack, {}, scored=True)
        launch = {"A": await_finder("A", guest_a, a_started)}
        time.sleep(4.0)  # PACE: Finder spatial restore settle (READINESS-WAITS.md section 5)
        console_a = guest_a.attach_console()
        driver_a = UiDriver(session=guest_a, console=console_a, artifacts_dir=artifacts,
                            guard_pipeline=guards.default_pipeline(allow=system_alert.ALLOWLIST))
        ui_rpc = rpc.RpcClient.connect(
            Path(rpc.socket_path_from_log(guest_a.log_text())), timeout=15.0)
        stack.callback(ui_rpc.close)
        driver_a.use_rpc_snapshots(ui_rpc)
        finder_ui.open_app(driver_a, PROBE_APP, folder_path=("TestOut",),
                           title_contains=PROBE_APP, timeout=60.0)
        launch["B_upper_bound"] = await_finder("B", guest_b, b_started)
        numbers["launch_to_finder_s"] = {**launch, "note": "both launched together; B's figure "
                                         "includes the time spent opening A's probe"}
        guests = {"A": guest_a, "B": guest_b}
        facts = {p.name: live_facts(p, guests[p.name]) for p in plans}
        result["live"] = {n: asdict(f) for n, f in facts.items()}
        check("running guests share no private resource", True, **check_live(list(facts.values())))
        check("a request sent to one Mac reaches only that Mac", True,
              **check_routing(guests, {n: Path(f.socket) for n, f in facts.items()},
                              {n: f.emu_pid for n, f in facts.items()}))
        openers = {n: image_openers(Path(f.image)) for n, f in facts.items()}
        check("each disk image is open in its own emulator only",
              openers == {n: [f.emu_pid] for n, f in facts.items()}, openers=openers)
        locked = {n: image_lock_held(Path(f.image)) for n, f in facts.items()}
        check("each emulator holds the one-writer lock on its disk", all(locked.values()), locked=locked)

        pid_a, pid_b = facts["A"].emu_pid, facts["B"].emu_pid
        numbers["idle"] = {  # A has the probe app open and idle; B sits at the Finder
            "A": {**cpu_share(pid_a, 2.0), "footprint": phys_footprint(pid_a)},
            "B": {**cpu_share(pid_b, 2.0), "footprint": phys_footprint(pid_b)}}
        numbers["apfs_private_bytes_at_finder"] = {p.name: apfs_private_bytes(p.image) for p in plans}

        # Does a hung Mac slow its sibling? Same instrument on B before and during A's hang.
        runner_b, console_b = guest_b.runner, guest_b.attach_console()
        numbers["b_capture_s"] = {"a_healthy": capture_times(console_b, artifacts)}

        # --- hang A
        console_a.capture(str(artifacts / "A-01-before-hang.png"))
        menu_a = {"control_changed": menu_press_draws(console_a, artifacts, "A-01-control")}
        sampler = HangSampler(Path(facts["A"].socket), pid_a, guest_a.boot_log)
        stack.callback(sampler.stop)
        for _ in range(4):
            sampler.take()
            time.sleep(1.1)
        control = list(sampler.samples)
        sampler.samples.clear()
        keys = rpc.RpcClient.connect(Path(facts["A"].socket), timeout=10.0)
        stack.callback(keys.close)
        watchdog._send_mac_key(keys, HANG_KEY)
        deadline = time.monotonic() + 40.0
        while HANG_WATCH_MARK not in guest_a.log_text():
            if time.monotonic() > deadline:
                raise RuntimeError("the emulator never reported the masked-interrupt hang")
            time.sleep(0.5)
        menu_a["hung_changed"] = menu_press_draws(console_a, artifacts, "A-02-hung")
        sampler.start()
        time.sleep(11.0)
        first = assess_hang(control, list(sampler.samples), guest_a.log_text(), menu_a)
        check("A is hung, by host observation", first["verdict"] == "HUNG", **first)
        numbers["hung"] = {**cpu_share(pid_a, 2.0), "footprint": phys_footprint(pid_a)}
        # Finished before B's first step. Read beside B's work, a write that landed ahead of the
        # reader would be in both hashes, and the comparison would miss it.
        a_disk_hung = sha256(plan_a.image)

        # --- B keeps working
        progress: list[dict[str, Any]] = []
        frames: list[dict[str, str]] = []

        def step(name: str, **detail: Any) -> None:
            progress.append({"step": name, "t": time.monotonic(), **detail})
            print(f"  [B] {name}", flush=True)

        numbers["b_capture_s"]["a_hung"] = capture_times(console_b, artifacts)
        # Why the qualified scope: at an idle Finder a plain snapshot is answered by whichever
        # process is current, often the Control Strip, and then shows no Finder windows (see the
        # quit_scope note in run_apps_922). It changes who answers, not what counts as opened.
        with uidump.foreground_snapshots():
            driver_b = apps._launch_simpletext(runner_b, console_b, artifacts, qualified=False)
        step("SimpleText opened", app_event=[ln for ln in guest_b.log_text().splitlines()
                                             if "[APP]" in ln and "SimpleText" in ln][-1:])
        console_b.type_text(nonce, delay=0.08)
        # Same settle test as the SimpleText lane, with a longer budget: on a loaded host one stalled
        # capture used the lane's whole 5 s and left no second frame to compare (2026-12-31).
        apps._wait_simpletext_typed_settle(driver_b, timeout=30.0)
        console_b.capture(str(artifacts / "B-02-typed.png"))
        apps._require_ocr_text(artifacts / "B-02-typed.png", "saved while", "other mac")
        step("typed line visible in B's console frame", frame_sha256=sha256(artifacts / "B-02-typed.png"))
        apps._simpletext_save_and_quit(runner_b, console_b, artifacts, driver_b, qualified_quit=True)
        step("document saved and SimpleText quit")
        console_b.capture(str(artifacts / "B-05-finder.png"))
        frames.append({"file": "B-05-finder.png", "sha256": sha256(artifacts / "B-05-finder.png")})
        result["b_picture"] = require_finder_picture(artifacts / "B-05-finder.png", apps.SAVE_NAME)
        numbers["b_after_work"] = {"footprint": phys_footprint(pid_b)}
        ui_b = rpc.RpcClient.connect(Path(facts["B"].socket), timeout=15.0)
        stack.callback(ui_b.close)
        # The Save dialog is this run's own. Everything after it is unexpected, and the guard below
        # starts at the same line, so no dialog falls between the two.
        expected, dialogs = only_the_save_dialog(guest_b.log_text(), "SimpleText", apps.SAVE_NAME)
        check("B showed SimpleText's Save dialog and no other", expected, **dialogs)
        driver_b2 = UiDriver(session=guest_b, console=console_b, artifacts_dir=artifacts,
                             guard_pipeline=guards.default_pipeline(
                                 allow=system_alert.ALLOWLIST, since_line=dialogs["saved_line"] + 1))
        driver_b2.use_rpc_snapshots(ui_b)
        log_b, shut_b = watchdog._shutdown_from_finder(guest_b, console_b, driver_b2.snapshot)
        step("Shut Down chosen in B's Special menu; power-off acknowledged",
             powerdown=shut_b["powerdown"])
        time.sleep(1.5)
        sampler.stop()
        result["b_progress"] = progress

        # --- A must have stayed hung throughout, and untouched on disk
        hang = assess_hang(control, sampler.samples, guest_a.log_text(), menu_a)
        result["hang"] = {**hang, "sampler_error": sampler.error}
        check("A stayed hung for all of B's work", hang["verdict"] == "HUNG" and not sampler.error,
              **result["hang"])
        inside = progress_inside_hang(progress, sampler.samples)
        check("every B step happened while A was hung", inside["inside"], **inside)
        a_disk_after_b = sha256(plan_a.image)
        check("A's disk did not change while B saved and shut down",
              a_disk_after_b == a_disk_hung, sha256=a_disk_after_b)

        # --- B's three-part verdict
        (artifacts / "B-run").mkdir()
        guest_b.runner.copy_artifacts(artifacts / "B-run")
        (artifacts / "B-boot.log").write_text(log_b, encoding="utf-8")
        manifest = artifacts / "screen_manifest.json"
        manifest.write_text(json.dumps({"frames": frames}, indent=2) + "\n", encoding="utf-8")
        screen = depot._run_screen_verdict(manifest, artifacts / "B-boot.log")
        dserr = failure_bundle.analyze_dserr(log_b)
        vm = vm_policy.read(log_b).to_dict()
        shutdown_clean = (shut_b["exit_code"] == 0 and shut_b["powerdown"]
                          and observe.saw_clean_shutdown(log_b))
        result["b_verdict"] = {
            "line": f"{'PASS' if screen['ok'] else 'FAIL'} shutdown="
                    f"{'clean' if shutdown_clean else 'not-clean'} dserr={dserr.status}",
            "screen": screen, "shutdown": shut_b, "vm": vm,
            "architecture": [ln.strip() for ln in log_b.splitlines()
                             if ln.startswith("[ARCHITECTURE]")][-1:],
            "sysv": [ln.strip() for ln in log_b.splitlines() if "[SYSV] osVersion=" in ln][:1],
            "fast_path": fast_path.receipts(log_b, runner="g96-1-two-macs (B)",
                                            best_effort_warning=True)}
        check("B: screen verdict, clean shutdown and no system error",
              screen["ok"] and shutdown_clean and dserr.status == "clean",
              line=result["b_verdict"]["line"])
        # Separate from the check above, so that a wrong ROM never reads as a bad shutdown.
        arm = {"vm_policy": vm_policy.policy_failures(log_b),
               "architecture": result["b_verdict"]["architecture"], "sysv": result["b_verdict"]["sysv"]}
        check("B ran Mac OS 9.2.2 on ROM v02.28 with a consistent memory setting",
              not arm["vm_policy"] and any("rom=v02.28" in x for x in arm["architecture"])
              and any("0x0922" in x for x in arm["sysv"]), **arm)

        # --- does anything throttle a hung guest? (indicative; after all scored evidence)
        from sse2e import _rpc_schema
        throttle: dict[str, Any] = {"unthrottled": cpu_share(pid_a, 2.0)}
        # Leave A time to be stopped here, not by the launcher's own time limit.
        a_age = time.monotonic() - a_started
        throttle["skipped"] = a_age > SLOT_TIMEOUT_S - 45
        for percent in () if throttle["skipped"] else (25, 1, 100):
            with rpc.RpcClient.connect(Path(facts["A"].socket), timeout=10.0) as client:
                client.invoke_int32(_rpc_schema.METHOD_SET_CPU_SPEED, percent)
            time.sleep(1.0)
            throttle[f"cpu_speed_{percent}"] = cpu_share(pid_a, 3.0)
        numbers["hung_throttle"] = throttle

        # --- stop A
        log_a = guest_a.log_text()
        (artifacts / "A-boot.log").write_text(log_a, encoding="utf-8")
        stopped = stop_hung(guest_a)
        with suppress(Exception):
            log_a = guest_a.runner.read_run_file("boot.log")
            (artifacts / "A-boot.log").write_text(log_a, encoding="utf-8")
        ended = classify_stopped(hang_verdict=hang["verdict"], exit_code=stopped["exit_code"],
                                 signals=stopped["signals"],
                                 powerdown=session._has_powerdown_ack(log_a))
        result["a_ending"] = {**stopped, **ended,
                              "rpc_socket_left_behind": Path(facts["A"].socket).exists(),
                              "discovery_left_behind": plan_a.discovery.exists(),
                              "dserr": failure_bundle.analyze_dserr(log_a).to_dict()}
        check("A was stopped by its lease PID and is not called clean", ended["expected"],
              **result["a_ending"])

    # --- offline, nothing mounted
    numbers["apfs_private_bytes_after_run"] = {p.name: apfs_private_bytes(p.image) for p in plans}
    doc = read_document(plan_b.image, apps.SAVE_NAME)
    resources = resource_map(doc["resource"])
    text = nonce.encode("ascii")
    result["document"] = {k: doc[k] for k in ("path", "same_name_paths", "type", "creator")} | {
        "data_bytes": len(doc["data"]), "resource_bytes": len(doc["resource"]),
        "resources": resources, "data_sha256": hashlib.sha256(doc["data"]).hexdigest(),
        "resource_sha256": hashlib.sha256(doc["resource"]).hexdigest()}
    check("B's document has the typed text, its resource fork and TEXT/ttxt",
          doc["data"] == text and bool(resources)
          and (doc["type"], doc["creator"]) == (DOC_TYPE, DOC_CREATOR), **result["document"])
    counts = {"source": count_bytes(source, text), "A": count_bytes(plan_a.image, text),
              "B": count_bytes(plan_b.image, text)}
    check("B's text is on B's disk and nowhere on A's or the source",
          counts["B"] >= 1 and counts["A"] == counts["source"] == 0, raw_hits=counts)
    vol_a, vol_b = read_volume(plan_a.image), read_volume(plan_b.image)
    names_a = [i["path"] for i in vol_a["inventory"] if i["name"] == apps.SAVE_NAME]
    diff_a = catalog_changes(base["inventory"], vol_a["inventory"])
    diff_b = catalog_changes(base["inventory"], vol_b["inventory"])
    result["catalog_changes"] = {"A": diff_a, "B": diff_b}
    result["volumes"] = {n: {k: v[k] for k in ("attributes", "cleanly_unmounted", "counters")}
                         for n, v in (("A", vol_a), ("B", vol_b))}
    check("A's catalog parses and has no copy of B's document", not names_a, found=names_a)
    check("B's volume was unmounted cleanly", vol_b["cleanly_unmounted"], attributes=vol_b["attributes"])
    check("the source disk is unchanged", sha256(source) == source_sha, sha256=source_sha)
    check("B's disk changed because B worked", sha256(plan_b.image) != b_disk_before)

    # Printed before the optional second boot, so a failure there cannot hide or erase this result.
    result["core"] = "PASS"
    print(f"G96-1-CORE: PASS checks={len(checks)}", flush=True)
    if args.reopen:
        reopen(plans, artifacts, result, check, nonce, doc)


def reopen(plans: Sequence[MacPlan], artifacts: Path, result: dict[str, Any],
           check: Callable[..., None], nonce: str, doc: Mapping[str, Any]) -> None:
    """Cold boot both disks again, side by side: A recovers from the stop, B still has its file."""
    import run_apps_922 as apps
    import run_g93_4_watchdog_spike as watchdog
    from sse2e import failure_bundle, finder as finder_ui, guards, observe, rpc, system_alert
    from sse2e.driver import UiDriver
    again = [MacPlan(p.name, p.image, p.discovery.parent.parent / "rpc2" / "endpoint",
                     p.dump_dir.with_name("ui2")) for p in plans]
    for p in again:
        p.discovery.parent.mkdir()
    out: dict[str, Any] = {}
    result["reopen"] = out
    with ExitStack() as stack:
        live = {}
        started = [(p, *start_mac(p, stack, {}, scored=True)) for p in again]
        for p, guest, began in started:
            timing = {"launch_to_finder_s": await_finder(p.name, guest, began)}
            console = guest.attach_console()
            client = rpc.RpcClient.connect(rpc.socket_path_from_log(guest.log_text()), timeout=15.0)
            stack.callback(client.close)
            driver = UiDriver(session=guest, console=console, artifacts_dir=artifacts,
                              guard_pipeline=guards.default_pipeline(allow=system_alert.ALLOWLIST))
            driver.use_rpc_snapshots(client)
            live[p.name] = (guest, console, driver)
            out[p.name] = {"timing": timing}
        time.sleep(4.0)  # PACE: Finder spatial restore settle (READINESS-WAITS.md section 5)
        _guest_b, console_b, driver_b = live["B"]
        parts = [x for x in str(doc["path"]).split("/") if x]
        folder = () if parts[:1] == ["Desktop Folder"] else (apps.VOLUME, *parts[:-1])
        finder_ui.open_app(driver_b, parts[-1], folder_path=folder, title_contains=parts[-1],
                           app_process_name="SimpleText", timeout=60.0)
        time.sleep(1.0)
        console_b.capture(str(artifacts / "B-10-reopened.png"))
        apps._require_ocr_text(artifacts / "B-10-reopened.png", nonce.split()[2], "other mac")
        finder_ui.quit_to_finder(driver_b, app_name="SimpleText", timeout=30.0)
        for name, (guest, console, driver) in live.items():
            console.capture(str(artifacts / f"{name}-11-second-boot.png"))
            log, shut = watchdog._shutdown_from_finder(guest, console, driver.snapshot)
            (artifacts / f"{name}-second-boot.log").write_text(log, encoding="utf-8")
            out[name].update(shutdown=shut, dserr=failure_bundle.analyze_dserr(log).to_dict(),
                             clean=shut["exit_code"] == 0 and observe.saw_clean_shutdown(log),
                             disk_repair_lines=[ln.strip() for ln in log.splitlines()
                                                if "epair" in ln][:4])
    for p in again:
        vol = read_volume(p.image)
        out[p.name]["cleanly_unmounted"] = vol["cleanly_unmounted"]
    after = read_document(again[1].image, apps.SAVE_NAME)
    check("both disks boot again and shut down cleanly",
          all(out[n]["clean"] and out[n]["dserr"]["status"] == "clean"
              and out[n]["cleanly_unmounted"] for n in ("A", "B")),
          A={k: out["A"][k] for k in ("clean", "dserr", "cleanly_unmounted")},
          B={k: out["B"][k] for k in ("clean", "dserr", "cleanly_unmounted")})
    check("B's document survived the second boot", after["data"] == doc["data"])


def guests_left(work: Path) -> list[str]:
    """Signs that a guest may still be running from `work`. Empty only if both looks found nothing.

    A guest whose lease cannot be read is not signalled by the session code, so it can outlive this
    run. Two looks: live processes started by this one, and processes that have a file in `work` open
    (an emulator whose launcher died is no longer our child). A look that fails counts as a sign:
    a folder left behind is cheaper than a disk deleted under a running Mac.
    """
    signs = []
    try:
        ps = subprocess.Popen(["ps", "-axo", "pid=,ppid=,stat=,command="], stdout=subprocess.PIPE, text=True)
        rows = [line.split(None, 3) for line in ps.communicate(timeout=30)[0].splitlines()]
        family, grew = {os.getpid()}, True
        while grew:
            more = {int(r[0]) for r in rows if int(r[1]) in family and int(r[0]) != ps.pid}
            grew, family = not more <= family, family | more
        signs += [f"process {r[0]} still runs: {r[3][:160]}" for r in rows
                  if int(r[0]) in family - {os.getpid()} and not r[2].startswith("Z")]
    except (OSError, ValueError, IndexError, subprocess.SubprocessError) as exc:
        signs.append(f"could not list processes: {exc}")
    try:
        opened = subprocess.run(["lsof", "-nP", "-t", "+D", str(work)], capture_output=True, text=True,
                                timeout=60, check=False).stdout
        signs += [f"process {pid} has a file in the work folder open" for pid in sorted(set(opened.split()))]
    except (OSError, subprocess.SubprocessError) as exc:
        signs.append(f"could not list open files: {exc}")
    return signs


def stop_on_signals() -> Callable[[], None]:
    """Turn SIGTERM, SIGHUP and Ctrl-C into `Terminated`, so the guests are stopped and the result is
    written. Later signals are ignored: they must not interrupt that. Returns the undo."""
    names = (signal.SIGTERM, signal.SIGHUP, signal.SIGINT)

    def handler(number: int, _frame: Any) -> None:
        for name in names:
            signal.signal(name, signal.SIG_IGN)
        raise Terminated(signal.Signals(number).name)

    old = {name: signal.getsignal(name) for name in names}
    for name in names:
        if old[name] != signal.SIG_IGN:  # nohup keeps its promise
            signal.signal(name, handler)

    def undo() -> None:
        for name, was in old.items():
            signal.signal(name, signal.SIG_DFL if was is None else was)
    return undo


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], epilog=(
        "Run it under `ns-host-lease shared`. It needs a second place in the shared boot pool and waits "
        f"{ADMISSION_WAIT_S} s for it. If an exclusive gate is queued, that gate goes first and this run "
        "ends UNMEASURED (exit 4); start it again when the gate is done."))
    parser.add_argument("--system", type=Path, help=f"clean installed 9.2.2 disk (default: {DISK_ASSET})")
    parser.add_argument("--probe-bin", type=Path, help="prebuilt long-spin WatchdogProbe.bin")
    parser.add_argument("--artifact-dir", type=Path)
    parser.add_argument("--work", type=Path, help="scratch for the two clones (default: under artifacts)")
    parser.add_argument("--keep-work", action="store_true")
    parser.add_argument("--reopen", action="store_true", help="cold boot both disks again at the end")
    parser.add_argument("--controls-only", action="store_true", help="run the negative controls, no guest")
    args = parser.parse_args(argv)
    artifacts = (args.artifact_dir or dumps_root() / time.strftime("g96-1-two-macs-%Y%m%d-%H%M%S")).resolve()
    artifacts.mkdir(parents=True)
    result: dict[str, Any] = {"schema": "g96-1-two-macs/1", "profile": PROFILE, "verdict": "UNMEASURED",
                              "checks": {}, "indicative": {}}
    code = 4
    restore_signals = stop_on_signals()
    try:
        result["negative_controls"] = run_controls(artifacts / "controls")
        shutil.rmtree(artifacts / "controls")
        for label, why in result["negative_controls"]["refused"].items():
            print(f"  [refused] {label}: {why}", flush=True)
        if args.controls_only:
            print(f"G96-1-CONTROLS: PASS refused={len(result['negative_controls']['refused'])} "
                  "(no guest launched; says nothing about G96-1)")
            result["verdict"], code = "CONTROLS-ONLY", 0
        else:
            from sse2e.ocr import OcrUnmeasured  # needs Pillow; --controls-only does not
            try:
                run_live(args, artifacts, result)
            except OcrUnmeasured as exc:
                # Other runners call this INCONCLUSIVE: text OCR cannot read does not prove a fault.
                raise Unmeasured(f"OCR: {exc}") from exc
            result["verdict"], code = "PASS", 0
    except Terminated as exc:
        result.update(verdict="UNMEASURED", error=f"stopped by {exc}")
        code = 4
    except (Unmeasured, FileNotFoundError) as exc:
        result.update(verdict="UNMEASURED", error=f"{type(exc).__name__}: {exc}")
        code = 4
    except Exception as exc:
        import traceback
        result.update(verdict="FAIL", error=f"{type(exc).__name__}: {exc}",
                      traceback=traceback.format_exc())
        code = 1
    finally:
        if "work" in result and not args.keep_work:
            left = guests_left(Path(result["work"]))
            if left:
                result["work_kept"] = left
                print(f"WARNING: a guest may still be running, so {result['work']} was kept:", *left,
                      sep="\n  ", flush=True)
            else:
                shutil.rmtree(result["work"], ignore_errors=True)
        (artifacts / "result.json").write_text(json.dumps(result, indent=2, default=str) + "\n",
                                               encoding="utf-8")
        restore_signals()
    if not args.controls_only:
        ending = result.get("a_ending", {})
        print(f"G96-1-VERDICT: {result['verdict']} "
              f"B=[{result.get('b_verdict', {}).get('line', 'unmeasured')}] "
              f"A=[{ending.get('classification', 'unmeasured')} "
              f"signals={','.join(ending.get('signals', [])) or 'none'} clean_shutdown=False] "
              f"{result.get('error', '')}".rstrip())
    print(f"artifacts: {artifacts}")
    return code


if __name__ == "__main__":
    raise SystemExit(main())
