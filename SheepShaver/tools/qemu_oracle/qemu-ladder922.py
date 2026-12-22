#!/usr/bin/env python3
"""QEMU 9.2.2 / v02.28 early-boot ladder: run, analyze, and compare with main (#2927 WP1).

Subcommands:
  build-plugin OUT.so          compile qemu-ladder922-plugin.c (needs qemu-plugin.h, glib)
  run --out DIR [--plugin SO]  one bounded QEMU mac99 TCG boot of the universal 9.2.2 ISO,
                               admitted read-only while paused, under ns-boot-lock + qemu-rig
  analyze DIR                  parse DIR/rt/qemu.log -> DIR/observation/ladder.json
  reach-env                    print the NS_M18_REACH value that observes the ROM rows on main
  compare LADDER.json BOOT.log main boot.log (REACH/EXC-CENSUS/SAVEREC-DEPTH) vs the QEMU ladder
  oracle-traj LADDER.json OUT [--compare CMP.json]
                               write an ss-trajdiff --oracle JSONL for the ROM (romrd) rows,
                               optionally carrying main-side WEAK rows from a compare JSON

Media: the ISO is resolved through the sheep launcher (`sheep resolve iso-922`, i.e. assets.toml
and NS_SHEEP_ISO_922), and must match the pinned universal 9.2.2 identity. Nothing proprietary is
read except at `run` time, and nothing is written next to it.

Truth rules: QEMU instruction counts drift by tens of percent between runs, so only ORDER is
compared. A main-side MISS from NS_M18_REACH is a sampled miss (the latch sees r24 only at DR
dispatch boundaries), never a certified negative. Rows main cannot observe are NOT-COMPARABLE and
never enter the order verdict.

`compare` first checks that both sides are this ladder's arm: main's own receipts
(`[S2B-ROM-ADMITTED] family=v02.28`, `[SYSV] osVersion=0x0922`, the final `[ARCHITECTURE]` line
with `rom=v02.28 vm=off`; since #3451 the main boot must pin `NS_M18_GUEST_VM_OFF=1`, because
the scoped default on that 256 MiB Coherent arm is guest-controlled, VM on) and the QEMU run's pinned ISO sha256 (from `ladder.json` or adjacent
`launch.json`); a missing or different receipt makes the result UNDETERMINED and no row is
compared (2026-11-12: a v02.27 / 9.2.1 run otherwise printed 12 rows REACHED). A REACH row the
latch itself marks `REGS UNRELIABLE` (r24-stale, never seen at an in-arena DR dispatch) is WEAK:
listed, never ordered, never a divergence. An observer whose ARMED line printed but whose exit report is missing (plain SIGTERM without
NS_TERM_DUMP=1 skips exit dumps per #2958) is ARMED-NO-REPORT, not "no data".
Verdicts and `compare` exit codes: NO-DIVERGENCE-FOUND (0; every ROM row an in-arena hit in QEMU
order -- absence of a finding, not a certified match), DIVERGED-CANDIDATE (1), UNDETERMINED (2).
"""
from __future__ import annotations

import argparse
import bisect
import collections
import hashlib
import json
import math
import os
import re
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parents[1]
REPO = HERE.parent.parent
PLUGIN_SRC = HERE / "qemu_oracle/qemu-ladder922-plugin.c"
SHEEP = HERE / "core/sheep"
# Same pinned identity as qemu-922-installer-media.py (universal Mac OS 9.2.2 installer, v02.28 ROM).
ISO_SHA256 = "ba65d1ec2d6a3892233fabb555ca4ede7ff02156e5c671117d5a5d5ed440189d"
QEMU_ROM_BASE = 0xffc00000
MAIN_ROM_BASE = 0x50000000
CENSUS_BKT = 100_000_000
SUN_PATH_USABLE = (104 if sys.platform == "darwin" else 108) - 1
WINDOW_S = 10
VEC_NAMES = {0x300: "dsi", 0x400: "isi", 0x500: "ext", 0x700: "program", 0x800: "fp-unavail",
             0x900: "dec", 0xc00: "sc", 0xf20: "altivec-unavail"}
# Main's [EXC-CENSUS] classes and the QEMU vectors they correspond to.
MAIN_CLASS_VEC = {"dec": 0x900, "ext": 0x500, "sc": 0xc00, "program": 0x700}
# KCall slot 5 (`twui r31, 5` / 0x0fff0005 = kcPowerDispatch) sites on exact v02.28 (#2948):
# 0x6806e8d4 is the 68k-arena slot-5 table word (0 hits on both rigs); 0x00f24fec is the relocated
# NanoKernel idle-loop inline trap executed when no MPCpuPlugin handles sc #46.
ARENA_KCALL5_PC = 0x6806e8d4
NK_IDLE_KCALL5_PC = 0x00f24fec
KCALL5_COMPARABILITY = "NOT-COMPARABLE"
KCALL5_COMPARABILITY_WHY = (
    "QEMU mac99 exposes /uni-n@f8000000 so Apple Core99Plugin attaches after extension load "
    "and handles idle via sc #46 (MPCpuPlugin -> MSR[POW] at 0x004380c8), leaving only "
    "early-boot 0x00f24fec kcall5 calls (14-18 in q1/r1/r2/r5); NewSheep has no /uni-n node "
    "so Core99Plugin declines to attach and NK idle falls back to inline 0x00f24fec kcall5 "
    "(kcPowerDispatch) for the whole run. Both rigs use via-cuda (not PMU) and both execute "
    "7400 MSR[POW] nap."
)

# ---------------------------------------------------------------- the ladder (single source)
# Ordered by the QEMU r2 measurement (2026-11-12, REPORT.md section 2). qemu = how the plugin
# observes it; main = how main observes it, or None with the reason it is NOT-COMPARABLE.
# Kinds: romrd (first emulator read of 68k ROM opcode ffc00000+off), pcfirst (first exec of a
# watched PPC PC), exc (first exception with that vector), lm (first store of a value to a 68k
# low-memory global), frame (screenshot; visual).
def _rom(off, name, note=""):
    return {"name": name, "qemu": {"kind": "romrd", "ea": QEMU_ROM_BASE + off},
            "main": {"kind": "reach", "pc": MAIN_ROM_BASE + off, "r24": MAIN_ROM_BASE + off + 2},
            "note": note}


LADDER = [
    {"name": "nk-first-rfi", "qemu": {"kind": "pcfirst", "label": "nk-rfi"},
     "main": None, "why": "relocated NanoKernel PC 0x00f24524: NS_PROBE_PC is blind to the "
     "relocated-NK decode cache and no other main observer times it"},
    # QEMU's first DEC comes ~215 instructions BEFORE the first KCall0 (r2 and q1, taken from the
    # [CENSUS] first_ic; the [EXC] log hides it behind its emu_started gate). Main's first logged
    # DEC follows two KCall0 deliveries: the timer models differ, so these two log rows are
    # reached-only on main and their mutual order is not compared.
    {"name": "first-dec", "qemu": {"kind": "exc", "vec": 0x900},
     "main": {"kind": "log", "re": r"\[EXC\] DEC delivered #\d+:"},
     "note": "main: reached-only; log lines cannot be ordered against REACH obs indices"},
    {"name": "emu-cold-entry", "qemu": {"kind": "pcfirst", "label": "kcall0"},
     "main": {"kind": "log", "re": r"\[EXC\] PROGRAM delivered #\d+: srr0=6806e8c0"},
     "note": "main: reached-only, as above"},
    {"name": "af0-fill", "qemu": {"kind": "lm", "lm": "DSErrCode", "val": 0xffffffff},
     "main": {"kind": "value", "cell": 0xaf0, "mask": 0xffff0000, "want": 0xffff0000},
     "note": "main: placed by the [0xaf0] value captured at each ROM row's first in-arena hit"},
    _rom(0x1fe, "rom-1fe"),
    # Main logs no EXT delivery line: "[EXC] EXT pending ASSERTED" is the host latch, printed
    # before the emulator's cold entry, so a log regex here measured a different event. The only
    # delivery witness is NS_EXC_CENSUS (exit count ext > 0, plus first_t in host monotonic seconds
    # since first delivery on current builds): places first-ext in host time alongside dec/sc/program,
    # while order against REACH obs indices or QEMU ic remains not comparable.
    {"name": "first-ext", "qemu": {"kind": "exc", "vec": 0x500},
     "main": {"kind": "census", "cls": "ext"},
     "note": "main: [EXC-CENSUS] total ext > 0 and first_t (host monotonic seconds since first "
             "delivery; order vs REACH obs / QEMU ic not comparable)"},
    _rom(0x268, "rom-268"),
    _rom(0x2c6, "rom-2c6", "move.w #$2000,sr (68k interrupts enabled)"),
    _rom(0x52f8a, "rom-52f8a", "first ScreenBase writer (QEMU store 19 instructions after the read)"),
    {"name": "screenbase-first", "qemu": {"kind": "lm", "lm": "ScrnBase", "val": 0x000c3410},
     "main": None, "why": "the value is a heap address on QEMU and a host framebuffer layout on "
     "main; the writer is row rom-52f8a"},
    _rom(0x300, "rom-300"),
    _rom(0x33a, "rom-33a"),
    # Opcode-read landmark only: ROM 70312 jsr, 7031c cmp.l $824, 70320 bne, 70322 move.l (a3),$824.
    # On QEMU the read comes ~629k instructions before the 81000000 store (q1 2595621036 ->
    # 2596250130; r2 2694349616 -> 2694968341), so it is most likely lookahead before the called
    # routine runs. It does NOT establish that 70322 wrote [0x824].
    _rom(0x70322, "rom-70322", "move.l (a3),$0824 under bne at 70320; read precedes the store by "
         "~629k instructions on QEMU (lookahead), so not established as the writer"),
    {"name": "screenbase-81000000", "qemu": {"kind": "lm", "lm": "ScrnBase", "val": 0x81000000},
     "main": None, "why": "0x81000000 is QEMU's framebuffer; main's video base differs by design"},
    _rom(0x33e, "rom-33e"),
    # unordered: interrupt-driven, so its place among ROM rows moves between QEMU runs (r2: after
    # rom-33e; q1 2026-11-12: between rom-300 and rom-33a). Reported, never order-checked.
    {"name": "first-saverec-alloc", "qemu": {"kind": "alloc"}, "unordered": True,
     "main": None, "why": "main samples depth at exception deliveries in host time; it has no "
     "allocator hook, so it cannot place the first allocation among ROM rows"},
    _rom(0x344, "rom-344", "bsr.l ffc01910"),
    _rom(0x34a, "rom-34a", "return from ffc01910 (v2's first missed landmark)"),
    _rom(0x354, "rom-354"),
    _rom(0x3600, "rom-3600"),
    # unordered: r2 put it between rom-3600 and rom-39bc, q1 between rom-344 and rom-34a.
    {"name": "first-depth2", "qemu": {"kind": "depth2"}, "unordered": True,
     "main": None, "why": "ordering needs the allocator hook main does not have; max depth is "
     "compared separately"},
    _rom(0x39bc, "rom-39bc", "BootDrive writer"),
    {"name": "bootdrive-store", "qemu": {"kind": "lm", "lm": "BootDrive(w)", "val": 0x0004, "width": 2},
     "main": None, "why": "drive number depends on the device layer (QEMU IDE vs main ATAPI); "
     "the writer is row rom-39bc"},
    {"name": "happy-mac", "qemu": {"kind": "frame"}, "main": None,
     "why": "visual only on QEMU; main has no Happy Mac marker"},
    {"name": "finder-ready", "qemu": {"kind": "frame"},
     "main": {"kind": "log", "re": r"\[READY\] desktop settled"}, "note": "outcome only"},
]
REACH_FIELDS = "[0xaf0],[0x824],[0x210]"


def reach_env() -> str:
    rows = [r for r in LADDER if r["main"] and r["main"]["kind"] == "reach"]
    if len(rows) > 16:
        raise SystemExit("NS_M18_REACH holds at most 16 targets")
    return ";".join("0x%08x:%s" % (r["main"]["r24"], REACH_FIELDS) for r in rows)


# ---------------------------------------------------------------- media + plugin
def resolve_iso(sheep: Path = SHEEP) -> Path:
    out = subprocess.run([str(sheep), "resolve", "iso-922"], capture_output=True, text=True)
    path = out.stdout.strip()
    if out.returncode or not path:
        raise ValueError("sheep could not resolve iso-922: %s" % (out.stderr.strip() or "no path"))
    p = Path(path)
    if not p.is_file():
        raise ValueError("resolved iso-922 is not a file: %s" % p)
    return p


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def plugin_build_cmd(out: Path, cc: str = "cc", include: str = "/opt/homebrew/include") -> list[str]:
    glib = subprocess.run(["pkg-config", "--cflags", "glib-2.0"], capture_output=True, text=True)
    return [cc, "-O2", "-Wall", "-fPIC", "-shared", "-Wl,-undefined,dynamic_lookup", "-I", include,
            *glib.stdout.split(), str(PLUGIN_SRC), "-o", str(out)]


def frame_schedule(frames_to: int) -> list[float]:
    """r2's schedule: 1 s steps to 6 s, 0.1 s from 7.0 to 13.9 s (gray/Happy Mac), then 1 s."""
    return ([x / 10 for x in range(10, 70, 10)] + [x / 10 for x in range(70, 140)] +
            [float(x) for x in range(14, frames_to + 1)])


def rig_argv(rundir: Path, timeout: int) -> list[str]:
    return [str(HERE / "core/ns-boot-lock.sh"), "shared", "--purpose",
            "qemu-ladder922 9.2.2 reference (TCG, read-only CD, outcome-only)", "--wait", "600", "--",
            str(HERE / "qemu_oracle/qemu-rig.sh"), "--rundir", str(rundir), "--ram-mib", "256",
            "--timeout", str(timeout), "--no-probes", "--qmp", "--log-cap", str(256 << 20), "--quit"]


def qemu_extra_args(plugin: Path, tick: int = 20_000_000) -> str:
    return ("-S -smp 1 -cpu 7400 -accel tcg -nic none -plugin %s,tick=%d -d plugin "
            "-trace ide_bus_exec_cmd -trace ide_atapi_cmd -trace cuda_packet_receive "
            "-trace pmu_dispatch_cmd" % (plugin, tick))


class Qmp:
    def __init__(self, path: Path):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.settimeout(10)
        self.s.connect(str(path))
        self.f = self.s.makefile("rwb")
        self.n = 0
        json.loads(self.f.readline())
        self.call("qmp_capabilities")

    def call(self, name, args=None):
        self.n += 1
        msg = {"execute": name, "id": self.n}
        if args is not None:
            msg["arguments"] = args
        self.f.write((json.dumps(msg) + "\n").encode())
        self.f.flush()
        while True:
            r = json.loads(self.f.readline())
            if r.get("id") == self.n:
                if "error" in r:
                    raise RuntimeError("QMP %s: %s" % (name, r["error"]))
                return r["return"]

    def close(self):
        try:
            self.f.close()
            self.s.close()
        except OSError:
            pass


def cmd_run(a) -> int:
    out = Path(a.out)
    rt, obs = out / "rt", out / "observation"
    if out.exists():
        print("ERROR: run dir exists: %s" % out, file=sys.stderr)
        return 2
    # Same bound qemu-rig.sh enforces (sun_path minus the NUL), checked BEFORE the ~2 GB ISO is
    # hashed and the run dir is created, so a long --out fails in milliseconds with nothing left.
    sock = os.path.abspath(str(rt / "qmp.sock"))
    if len(sock) > SUN_PATH_USABLE:
        print("ERROR: --out too long: QMP socket path %s is %d bytes, limit %d; use a short dir "
              "such as /tmp/ql-N" % (sock, len(sock), SUN_PATH_USABLE), file=sys.stderr)
        return 2
    try:
        iso = Path(a.iso) if a.iso else resolve_iso()
        iso_sha = sha256(iso)
        if iso_sha != ISO_SHA256:
            raise ValueError("ISO identity mismatch: %s sha256=%s" % (iso, iso_sha))
    except (OSError, ValueError) as e:
        print("ERROR: media admission refused: %s" % e, file=sys.stderr)
        return 2
    rt.mkdir(parents=True)
    obs.mkdir()
    plugin = Path(a.plugin) if a.plugin else obs / "qemu-ladder922-plugin.so"
    if not a.plugin:
        subprocess.run(plugin_build_cmd(plugin), check=True)
    qemu_bin = a.qemu or shutil.which("qemu-system-ppc") or "/opt/homebrew/bin/qemu-system-ppc"
    res = {"schema": "qemu-ladder922-run/1", "iso": str(iso), "iso_sha256": iso_sha,
           "plugin_sha256": sha256(plugin), "plugin_src_sha256": sha256(PLUGIN_SRC),
           "load_before": os.getloadavg(),
           "repo_head": subprocess.run(["git", "rev-parse", "HEAD"], cwd=REPO, capture_output=True,
                                       text=True).stdout.strip(), "frames": []}
    env = {"PATH": "/usr/bin:/bin:/usr/sbin:/sbin:/opt/homebrew/bin", "HOME": os.environ.get("HOME", ""),
           "LANG": "C", "CD_IMAGE": str(iso), "QEMU_BIN": qemu_bin,
           "QEMU_EXTRA_ARGS": qemu_extra_args(plugin)}
    argv = rig_argv(rt, a.timeout)
    res.update(argv=argv, env=env)
    (obs / "launch.json").write_text(json.dumps(res, indent=1))
    t_start = time.time()
    pid = None
    with open(obs / "rig.log", "wb") as lg:
        p = subprocess.Popen(argv, cwd=REPO, env=env, stdout=lg, stderr=subprocess.STDOUT)
        res["wrapper_pid"] = p.pid
        deadline = time.monotonic() + 700
        while not ((rt / "qemu.pid").exists() and (rt / "qmp.sock").exists()):
            if p.poll() is not None or time.monotonic() > deadline:
                res["refused"] = "rig ended or QMP deadline before launch"
                (obs / "result.json").write_text(json.dumps(res, indent=1))
                print(json.dumps({"refused": res["refused"], "wrapper_rc": p.poll()}))
                return 3
            time.sleep(0.2)
        pid = int((rt / "qemu.pid").read_text())
        res["qemu_pid"] = pid
        q = Qmp(rt / "qmp.sock")
        st = q.call("query-status")
        cpus = q.call("query-cpus-fast")
        mem = q.call("query-memory-size-summary")
        blk = [b["inserted"] for b in q.call("query-block") if "inserted" in b]
        res["admission"] = {"status": st, "cpus": len(cpus), "mem": mem,
                            "media": [b.get("file") for b in blk], "ro": [b.get("ro") for b in blk]}
        # Admission while paused: one CPU, 256 MiB, and the ISO as the sole read-only medium.
        if st.get("running") or len(cpus) != 1 or mem.get("base-memory") != 256 << 20 or \
                len(blk) != 1 or blk[0].get("ro") is not True:
            res["refused"] = "admission failed; guest never continued"
            q.close()
            p.wait(timeout=a.timeout + 300)
            (obs / "result.json").write_text(json.dumps(res, indent=1))
            print(json.dumps({"refused": res["refused"]}))
            return 3
        q.call("cont")
        t0 = time.time()
        res["cont_t_us"] = int(t0 * 1e6)
        for k in frame_schedule(a.frames_to):
            while time.time() < t0 + k and p.poll() is None:
                time.sleep(0.05)
            if p.poll() is not None:
                res["early_exit_at"] = k
                break
            f = obs / ("f%04d.png" % int(k * 10))
            try:
                tq = time.time()
                q.call("screendump", {"filename": str(f), "format": "png"})
                res["frames"].append({"k": k, "t_us": int(tq * 1e6), "file": f.name})
            except (OSError, RuntimeError, ValueError) as e:
                res["frames"].append({"k": k, "error": repr(e)})
        q.close()
        res["wrapper_rc"] = p.wait(timeout=a.timeout + 300)
    res["wall_s"] = time.time() - t_start
    res["load_after"] = os.getloadavg()
    res["qemu_pid_alive_after"] = subprocess.run(["ps", "-p", str(pid)],
                                                 capture_output=True).returncode == 0
    (obs / "result.json").write_text(json.dumps(res, indent=1))
    print(json.dumps({k: res.get(k) for k in ("qemu_pid", "wrapper_rc", "qemu_pid_alive_after",
                                               "wall_s", "load_before", "load_after")}))
    return 0 if not res["qemu_pid_alive_after"] else 4


# ---------------------------------------------------------------- QEMU log analysis
_IC = re.compile(r"\bic=(\d+)")
_KV = re.compile(r"(\w+(?:\([^)]*\))?)=(\S+)")


def parse_qemu_log(lines) -> dict:
    """Pure parser over plugin lines. Returns the raw facts analyze() needs."""
    d = {"ticks": [], "romrd": {}, "pcfirst": {}, "pcsum": {}, "lm": [], "alloc": [], "rel": [], "slot15": [],
         "exc_first": {}, "census": [], "final": None, "depth": None, "install": None,
         "romrdsum": {}, "caps": {}}
    for ln in lines:
        if not ln.startswith("["):
            continue
        tag = ln.split("]", 1)[0] + "]"
        if tag == "[TICK]":
            t = re.search(r"t_us=(\d+)", ln)
            d["ticks"].append((int(t.group(1)), int(_IC.search(ln).group(1))))
        elif tag == "[ROMRD]":
            m = re.search(r"ea=([0-9a-f]+) ic=(\d+) t_us=(\d+) pc=([0-9a-f]+)", ln)
            ea = int(m.group(1), 16)
            d["romrd"].setdefault(ea, {"ic": int(m.group(2)), "t_us": int(m.group(3)),
                                       "pc": int(m.group(4), 16)})
        elif tag == "[ROMRDSUM]":
            m = re.search(r"ea=([0-9a-f]+) n=(\d+)", ln)
            d["romrdsum"][int(m.group(1), 16)] = int(m.group(2))
        elif tag == "[PCFIRST]":
            p = ln.split()
            d["pcfirst"][p[1]] = int(_IC.search(ln).group(1))
        elif tag == "[PCSUM]":
            p = ln.split()
            kv = dict(_KV.findall(ln))
            if len(p) >= 2 and "pc" in kv and "hits" in kv:
                d["pcsum"][p[1]] = {
                    "pc": int(kv["pc"], 16),
                    "hits": int(kv["hits"]),
                    "first_ic": int(kv["first_ic"]) if "first_ic" in kv else 0,
                    "last_ic": int(kv["last_ic"]) if "last_ic" in kv else 0,
                }
        elif tag == "[LM]":
            p = ln.split()
            kv = dict(_KV.findall(ln))
            d["lm"].append({"name": p[1], "val": int(kv["val"], 16), "pa": int(kv["pa"], 16),
                            "sz": int(kv["sz"]), "ic": int(kv["ic"]), "pc": int(kv["pc"], 16)})
        elif tag in ("[ALLOC]", "[REL]", "[SLOT15]"):
            kv = dict(_KV.findall(ln))
            row = {"ic": int(kv["ic"]), "depth": int(kv["depth"])}
            d[{"[ALLOC]": "alloc", "[REL]": "rel", "[SLOT15]": "slot15"}[tag]].append(row)
        elif tag.startswith("[EXC"):
            kv = dict(_KV.findall(ln))
            vec = int(kv["to"], 16) & 0xffff
            d["exc_first"].setdefault(vec, int(kv["ic"]))
        elif tag == "[CENSUS]":
            p = ln.split()
            kv = dict(_KV.findall(ln))
            d["census"].append({"bkt": int(p[1]), "type": int(p[2]), "to": int(p[3], 16),
                                "frm": int(p[4], 16), "count": int(kv["count"]),
                                "first_ic": int(kv["first_ic"])})
        elif tag == "[FINAL]":
            d["final"] = int(_IC.search(ln).group(1))
            # A log cap that was hit means the per-event lines ([ALLOC]/[REL]/[EXC-U]) are
            # incomplete; the summaries ([DEPTH], [CENSUS]) stay whole. Older plugins print
            # no cap_hit field, so the count is compared with its cap here.
            d["caps"] = {k: {"logged": int(n), "cap": int(c), "hit": int(n) >= int(c)}
                         for k, n, c in re.findall(r"(\w+)=(\d+)\(cap (\d+)\)", ln)}
        elif tag == "[DEPTH]":
            m = re.search(r"max=(\d+) at_ic=(\d+)", ln)
            hist = {int(k): int(v) for k, v in re.findall(r"\bd(\d+)=(\d+)", ln)}
            d["depth"] = {"max": int(m.group(1)), "at_ic": int(m.group(2)), "hist": hist}
        elif tag == "[LADDER]":
            d["install"] = ln.strip()
    d["ticks"].sort()
    # First exception per vector from the [CENSUS] summary, which counts EVERY discontinuity. The
    # [EXC] lines are gated on the emulator having been translated (emu_started), so they miss the
    # first DEC at the cold-entry rfi; taking them alone made first-dec the SECOND DEC.
    for c in d["census"]:
        vec = c["to"] & 0xffff
        if vec not in d["exc_first"] or c["first_ic"] < d["exc_first"][vec]:
            d["exc_first"][vec] = c["first_ic"]
    return d


def landmark_ic(row: dict, facts: dict):
    q = row["qemu"]
    k = q["kind"]
    if k == "romrd":
        hit = facts["romrd"].get(q["ea"])
        return hit["ic"] if hit else None
    if k == "pcfirst":
        return facts["pcfirst"].get(q["label"])
    if k == "exc":
        return facts["exc_first"].get(q["vec"])
    if k == "lm":
        width = q.get("width", 4)
        mask = (1 << (8 * width)) - 1
        for s in facts["lm"]:
            # 68k low memory is guest-physical 0x4000+cell on QEMU (logical 0 -> PA 0x4000).
            if s["name"] == q["lm"] and (s["pa"] & 0xfffff000) == 0x4000 and \
                    s["sz"] == width and (s["val"] & mask) == q["val"]:
                return s["ic"]
        return None
    if k == "alloc":
        return facts["alloc"][0]["ic"] if facts["alloc"] else None
    if k == "depth2":
        return next((r["ic"] for r in facts["alloc"] if r["depth"] >= 2), None)
    return None   # frame: visual


def ic_to_t(ticks, ic):
    """Host seconds (t_us) for an instruction count, interpolated from [TICK] samples."""
    if not ticks:
        return None
    ics = [i for _, i in ticks]
    k = bisect.bisect_left(ics, ic)
    if k == 0:
        return ticks[0][0]
    if k >= len(ticks):
        return ticks[-1][0]
    (t0, i0), (t1, i1) = ticks[k - 1], ticks[k]
    return t0 + (t1 - t0) * (ic - i0) / max(1, i1 - i0)


def census_by_vector(census, lo: int, hi: int | None) -> dict:
    """Sum whole 100M buckets inside [lo, hi). Partial edge buckets are excluded, not prorated."""
    out = collections.Counter()
    for c in census:
        b0 = c["bkt"] * CENSUS_BKT
        if b0 >= lo and (hi is None or b0 + CENSUS_BKT <= hi):
            out[VEC_NAMES.get(c["to"] & 0xffff, "0x%x" % (c["to"] & 0xffff))] += c["count"]
    return dict(sorted(out.items()))


def census_time_windows(census, ticks, t0_us: int) -> dict:
    """Per-10 s host-time windows from t0, for the main-comparable vectors. A bucket is placed
    by its first_ic's time; buckets are 100M instructions (~0.5 s on QEMU), so edges blur."""
    win = collections.defaultdict(collections.Counter)
    for c in census:
        name = VEC_NAMES.get(c["to"] & 0xffff)
        if name not in MAIN_CLASS_VEC:
            continue
        t = ic_to_t(ticks, c["first_ic"])
        if t is None or t < t0_us:
            continue
        win[int((t - t0_us) / 1e6 // WINDOW_S) * WINDOW_S][name] += c["count"]
    return {str(k): dict(v) for k, v in sorted(win.items())}


def kcall5_summary(facts: dict) -> dict:
    """Count QEMU KCall slot-5 (kcPowerDispatch) hits at both the 68k-arena slot (0x6806e8d4)
    and the relocated exact-v02.28 NK idle inline trap (0x00f24fec). Uses [PCSUM] when present
    (plugins with nk-idle-kcall5) and falls back to [CENSUS] (to=0x0700, from=pc) so older
    archived captures still report their real early-boot 0x00f24fec calls (#2948). Does NOT
    establish comparability against main's post-extension count (see KCALL5_COMPARABILITY_WHY)."""
    pcsum = facts.get("pcsum") or {}
    census = facts.get("census") or []

    def _from_census(pc: int):
        hits = 0
        first_ic = None
        for c in census:
            if (c["to"] & 0xffff) == 0x700 and c["frm"] == pc:
                hits += c["count"]
                if first_ic is None or c["first_ic"] < first_ic:
                    first_ic = c["first_ic"]
        return hits, first_ic

    if "kcall5" in pcsum:
        arena_hits = pcsum["kcall5"]["hits"]
        arena_source = "pcsum"
    else:
        arena_hits, _ = _from_census(ARENA_KCALL5_PC)
        arena_source = "census"

    if "nk-idle-kcall5" in pcsum:
        nk_idle_hits = pcsum["nk-idle-kcall5"]["hits"]
        nk_idle_first_ic = pcsum["nk-idle-kcall5"]["first_ic"] if nk_idle_hits else None
        nk_idle_source = "pcsum"
    else:
        nk_idle_hits, nk_idle_first_ic = _from_census(NK_IDLE_KCALL5_PC)
        if nk_idle_first_ic is None and "nk-idle-kcall5" in (facts.get("pcfirst") or {}):
            nk_idle_first_ic = facts["pcfirst"]["nk-idle-kcall5"]
        nk_idle_source = "census"

    return {
        "arena_pc": "0x%08x" % ARENA_KCALL5_PC,
        "arena_hits": arena_hits,
        "arena_source": arena_source,
        "nk_idle_pc": "0x%08x" % NK_IDLE_KCALL5_PC,
        "nk_idle_hits": nk_idle_hits,
        "nk_idle_first_ic": nk_idle_first_ic,
        "nk_idle_source": nk_idle_source,
        "total_hits": arena_hits + nk_idle_hits,
    }


def analyze(facts: dict) -> dict:
    rows = []
    for r in LADDER:
        ic = landmark_ic(r, facts)
        rows.append({"name": r["name"], "qemu_kind": r["qemu"]["kind"], "unordered": bool(r.get("unordered")),
                     "qemu_ic": ic, "qemu_reached": None if r["qemu"]["kind"] == "frame" else ic is not None})
    measured = [x for x in rows if x["qemu_ic"] is not None and not x["unordered"]]
    order_ok = all(a["qemu_ic"] <= b["qemu_ic"] for a, b in zip(measured, measured[1:]))
    emu = facts["pcfirst"].get("kcall0")
    end = next((x["qemu_ic"] for x in rows if x["name"] == "bootdrive-store"), None)
    emu_t = ic_to_t(facts["ticks"], emu) if emu is not None else None
    allocs = len(facts["alloc"])
    caps_hit = sorted(k for k, v in facts.get("caps", {}).items() if v["hit"])
    return {
        "schema": "qemu-ladder922-analysis/1",
        "plugin_install": facts["install"], "final_ic": facts["final"],
        # False when the plugin's [FINAL] summary is missing (QEMU killed before at_exit) or a
        # per-event log cap was hit: rows and summaries may then be partial. analyze exits 3.
        "capture_complete": facts["final"] is not None and not caps_hit,
        "log_caps_hit": caps_hit,
        "rows": rows,
        "ladder_order_matches_table": order_ok,
        "out_of_order": [(a["name"], b["name"]) for a, b in zip(measured, measured[1:])
                         if a["qemu_ic"] > b["qemu_ic"]],
        "census_emu_to_bootdrive": census_by_vector(facts["census"], emu, end) if emu and end else None,
        "census_emu_to_end": census_by_vector(facts["census"], emu, None) if emu else None,
        "census_windows_from_emu_s": census_time_windows(facts["census"], facts["ticks"], emu_t)
        if emu_t else None,
        "kcall5": kcall5_summary(facts),
        "saverec": {"depth": facts["depth"], "allocs_logged": allocs, "releases_logged": len(facts["rel"]),
                    "slot15": len(facts["slot15"])},
        "limits": "ic is the plugin's per-instruction ENTRY count; runs drift by tens of percent; "
                  "census buckets are whole 100M-instruction buckets (edges excluded)",
    }


def cmd_analyze(a) -> int:
    run = Path(a.run)
    log = run / "rt" / "qemu.log"
    facts = parse_qemu_log(log.read_text(errors="replace").splitlines())
    if facts["install"] is None:
        print("ERROR: no [LADDER] install line in %s; not a ladder922 capture" % log, file=sys.stderr)
        return 2
    out = analyze(facts)
    # Carry the run's media identity into the ladder so `compare` can check it later.
    launch = run / "observation" / "launch.json"
    if launch.is_file():
        out["iso_sha256"] = json.loads(launch.read_text()).get("iso_sha256")
    (run / "observation").mkdir(exist_ok=True)
    (run / "observation" / "ladder.json").write_text(json.dumps(out, indent=1))
    for r in out["rows"]:
        print("%-22s %-8s %s" % (r["name"], r["qemu_kind"], r["qemu_ic"]))
    print("order matches LADDER table:", out["ladder_order_matches_table"], out["out_of_order"])
    print("census emu->bootdrive:", out["census_emu_to_bootdrive"])
    print("save-record depth:", out["saverec"])
    if facts["final"] is None:
        print("ERROR: no [FINAL] line in %s: the plugin's exit summary is missing (QEMU killed "
              "before at_exit?); [DEPTH]/[CENSUS] and the rows may be partial. capture_complete=false"
              % log, file=sys.stderr)
        return 3
    if out["log_caps_hit"]:
        print("ERROR: plugin log cap hit (%s): per-event lines are incomplete; capture_complete=false"
              % ", ".join(out["log_caps_hit"]), file=sys.stderr)
        return 3
    return 0


# ---------------------------------------------------------------- main boot.log
# This ladder's arm, as main's own receipts print it (formats from the 2026-11-12 WP1 boots).
ARM_ROM_FAMILY = "v02.28"
ARM_OS_VERSION = "0922"
ARM_VM = "off"
# #3451: an oracle differential compares against a VM-off QEMU arm, so the main boot pins the
# explicit hybrid opt-out; the scoped default would otherwise boot this arm VM-on.
ARM_VM_PIN = "NS_M18_GUEST_VM_OFF=1"
_ARCH_FINAL = re.compile(r"\[ARCHITECTURE\] architecture=(\S+)(.*)")


def parse_main_log(lines) -> dict:
    d = {"reach": {}, "reach_void": False, "reach_scope": False, "reach_armed": False,
         "reach_reported": False,
         "log_hits": {}, "exc_census": None, "exc_first_t": None, "exc_windows": {}, "exc_slots": {},
         "saverec": None, "saverec_warn": None, "saverec_armed": False, "exc_census_armed": False,
         "rom_family": None, "os_version": None, "architecture": None}
    for ln in lines:
        m = re.search(r"\[S2B-ROM-ADMITTED\] family=(\S+)", ln)
        if m and d["rom_family"] is None:
            d["rom_family"] = m.group(1)
        m = re.search(r"\[SYSV\] osVersion=0x([0-9a-fA-F]+)", ln)
        if m and d["os_version"] is None:
            d["os_version"] = m.group(1).lower().rjust(4, "0")
        # The final selection line, not "[ARCHITECTURE] SELECTING ...": the last one wins.
        m = _ARCH_FINAL.search(ln)
        if m:
            kv = dict(re.findall(r"\b(rom|vm)=(\S+)", m.group(2).split(" -- ", 1)[0]))
            d["architecture"] = {"architecture": m.group(1), "rom": kv.get("rom"), "vm": kv.get("vm")}
        if "[REACH] armed:" in ln:
            d["reach_armed"] = True
        elif "[REACH] VOID" in ln:
            d["reach_void"] = True
        elif "[REACH] SCOPE" in ln:
            d["reach_scope"] = True
        m = re.search(r"\[REACH\] 0x([0-9a-f]{8}) (HIT \(first obs #(\d+), in-arena hits=(\d+)\)|MISS|UNMEASURED)(.*)", ln)
        if m:
            d["reach_reported"] = True
            tgt = int(m.group(1), 16)
            if m.group(3):
                fields = {int(a, 16): int(v, 16) for a, v in re.findall(r"\[0x([0-9a-f]+)\]=0x([0-9a-f]+)", m.group(5))}
                # Reliable = the latch saw the target at an in-arena DR dispatch. Its own
                # "REGS UNRELIABLE: r24-stale ... never seen at an in-arena DR dispatch" text (and
                # hits=0) mean the first observation is a stale r24 at a native/A-trap seam.
                d["reach"][tgt] = {"verdict": "HIT", "obs": int(m.group(3)), "hits": int(m.group(4)),
                                   "fields": fields,
                                   "reliable": "REGS UNRELIABLE" not in m.group(5) and int(m.group(4)) > 0}
            else:
                d["reach"].setdefault(tgt, {"verdict": m.group(2).split()[0]})
        if "[EXC-CENSUS] ARMED" in ln:
            d["exc_census_armed"] = True
        m = re.search(r"\[EXC-CENSUS\] total dec=(\d+) ext=(\d+) sc=(\d+) program=(\d+)", ln)
        if m:
            d["exc_census"] = dict(zip(("dec", "ext", "sc", "program"), map(int, m.groups())))
        m = re.search(r"\[EXC-CENSUS\] first_t dec=(\S+) ext=(\S+) sc=(\S+) program=(\S+)", ln)
        if m:
            first_t = {}
            for cls, raw in zip(("dec", "ext", "sc", "program"), m.groups()):
                if raw == "none":
                    first_t[cls] = None
                else:
                    try:
                        val = float(raw)
                    except ValueError:
                        val = None
                    first_t[cls] = val if (val is not None and math.isfinite(val) and val >= 0.0) else None
            d["exc_first_t"] = first_t
        m = re.search(r"\[EXC-CENSUS\] window t=(\d+)\+? dec=(\d+) ext=(\d+) sc=(\d+) program=(\d+)", ln)
        if m:
            d["exc_windows"][m.group(1)] = dict(zip(("dec", "ext", "sc", "program"), map(int, m.groups()[1:])))
        if "[EXC-CENSUS] program_slot" in ln:
            d["exc_slots"] = {k: int(v) for k, v in re.findall(r"(kcall\d+|nonslot)=(\d+)", ln)}
        if "[SAVEREC-DEPTH] ARMED" in ln:
            d["saverec_armed"] = True
        if "[SAVEREC-DEPTH] WARN" in ln and d["saverec_warn"] is None:
            d["saverec_warn"] = ln.strip()
        m = re.search(r"\[SAVEREC-DEPTH\] ecb=0x([0-9a-f]+) samples=(\d+) translate_fail=(\d+) exist=0x([0-9a-f]+) "
                      r"pool_records=(\d+) inuse_changes=(\d+) max_depth=(\d+).*verdict=(\S+)", ln)
        if m:
            d["saverec"] = {"ecb": m.group(1), "samples": int(m.group(2)), "translate_fail": int(m.group(3)),
                            "exist": m.group(4), "pool_records": int(m.group(5)),
                            "inuse_changes": int(m.group(6)), "max_depth": int(m.group(7)),
                            "verdict": m.group(8),
                            "hist": {int(k): int(v) for k, v in re.findall(r"\bd(\d+)=(\d+)", ln.split("hist:", 1)[-1])}}
        for r in LADDER:
            mm = r["main"]
            if mm and mm["kind"] == "log" and r["name"] not in d["log_hits"] and re.search(mm["re"], ln):
                d["log_hits"][r["name"]] = True
    return d


def arm_problems(ladder: dict, main: dict, qemu_iso_sha256=None) -> list[str]:
    """Every reason the two sides are not this ladder's arm. Empty = admitted.
    Main: the boot's own in-band receipts. QEMU: the run's pinned ISO identity (required)."""
    out = []
    if main["rom_family"] is None:
        out.append("main: no [S2B-ROM-ADMITTED] receipt (ROM identity unrecorded)")
    elif main["rom_family"] != ARM_ROM_FAMILY:
        out.append("main: [S2B-ROM-ADMITTED] family=%s, ladder needs %s" % (main["rom_family"], ARM_ROM_FAMILY))
    if main["os_version"] is None:
        out.append("main: no [SYSV] osVersion receipt (OS version unrecorded)")
    elif main["os_version"] != ARM_OS_VERSION:
        out.append("main: [SYSV] osVersion=0x%s, ladder needs 0x%s" % (main["os_version"], ARM_OS_VERSION))
    arch = main["architecture"]
    if arch is None:
        out.append("main: no final [ARCHITECTURE] line (ROM/VM state unrecorded)")
    else:
        if arch["rom"] != ARM_ROM_FAMILY:
            out.append("main: [ARCHITECTURE] rom=%s, ladder needs %s" % (arch["rom"] or "(absent)", ARM_ROM_FAMILY))
        if arch["vm"] != ARM_VM:
            out.append("main: [ARCHITECTURE] vm=%s, ladder needs vm=%s (boot main with %s, #3451)"
                       % (arch["vm"] or "(absent)", ARM_VM, ARM_VM_PIN))
    iso = qemu_iso_sha256 if qemu_iso_sha256 is not None else ladder.get("iso_sha256")
    if not isinstance(iso, str) or not iso:
        out.append("qemu: no ISO sha256 receipt (neither ladder.json nor launch.json recorded iso_sha256)")
    elif iso != ISO_SHA256:
        out.append("qemu: run ISO sha256=%s is not the pinned universal 9.2.2 identity" % iso)
    return out


def _section_status(armed: bool, report) -> str:
    if report:
        return "REPORTED"
    return "ARMED-NO-REPORT" if armed else "NOT-ARMED"


def compare(ladder: dict, main: dict, qemu_iso_sha256=None) -> dict:
    problems = arm_problems(ladder, main, qemu_iso_sha256)
    iso = qemu_iso_sha256 if qemu_iso_sha256 is not None else ladder.get("iso_sha256")
    arm = {"main_rom_family": main["rom_family"], "main_os_version": main["os_version"],
           "main_architecture": main["architecture"],
           "qemu_iso_sha256": iso if (isinstance(iso, str) and iso) else None,
           "problems": problems}
    if problems:
        # Refuse to build rows at all: a wrong-arm table read like evidence (2026-11-12 main1).
        return {"schema": "qemu-ladder922-compare/2", "verdict": "UNDETERMINED",
                "undetermined_reasons": ["WRONG-ARM: " + p for p in problems], "arm": arm,
                "rows": [], "first_divergence": None}
    sections = {"reach": _section_status(main["reach_armed"], main["reach_reported"]),
                "exc_census": _section_status(main["exc_census_armed"], main["exc_census"]),
                "saverec": _section_status(main["saverec_armed"], main["saverec"])}
    qrows = {r["name"]: r for r in ladder["rows"]}
    ft_map = main.get("exc_first_t")
    table, seq, weak = [], [], []
    for r in LADDER:
        q = qrows.get(r["name"], {})
        row = {"name": r["name"], "qemu": "REACHED" if q.get("qemu_ic") is not None else
               ("VISUAL" if r["qemu"]["kind"] == "frame" else "NOT-REACHED"), "qemu_ic": q.get("qemu_ic")}
        mm = r["main"]
        if mm is None:
            row.update(main="NOT-COMPARABLE", why=r["why"])
        elif mm["kind"] == "reach":
            rr = main["reach"].get(mm["r24"])
            if sections["reach"] == "ARMED-NO-REPORT":
                row.update(main="UNMEASURED (ARMED-NO-REPORT: REACH armed, exit report missing)")
            elif not main["reach_armed"] or main["reach_void"] or rr is None or rr["verdict"] == "UNMEASURED":
                row.update(main="UNMEASURED")
            elif rr["verdict"] == "HIT" and rr["reliable"]:
                row.update(main="REACHED", obs=rr["obs"], fields=rr.get("fields"))
                seq.append((r["name"], rr["obs"]))
            elif rr["verdict"] == "HIT":
                # The latch's own flag: never ordered, never a divergence (lead correction 2026-11-12).
                row.update(main="WEAK (REGS UNRELIABLE: r24-stale, never seen at an in-arena DR dispatch)",
                           obs=rr["obs"])
                weak.append({"name": r["name"], "obs": rr["obs"]})
            elif main["reach_scope"]:
                # "[REACH] SCOPE": the latch's seams stop at the VM-shadow publish, so its own text
                # says this MISS "is NOT a true negative for the run".
                row.update(main="UNMEASURED (MISS pre-publish only; latch says not a negative)")
            else:
                row.update(main="MISS (sampled, not certified)")
        elif mm["kind"] == "log":
            row.update(main="REACHED (order not comparable)" if main["log_hits"].get(r["name"]) else "NOT-SEEN")
        elif mm["kind"] == "census":
            if sections["exc_census"] == "REPORTED":
                cls = mm["cls"]
                n = main["exc_census"][cls]
                ft = ft_map.get(cls) if isinstance(ft_map, dict) else None
                if n:
                    if ft is not None:
                        row.update(
                            main="REACHED (first_t=%.6fs, count %d; host monotonic time, order vs REACH/QEMU ic not comparable)"
                                 % (ft, n),
                            main_first_t_s=ft,
                            main_first_t_clock="host-monotonic-since-first-delivery",
                        )
                    else:
                        row.update(main="REACHED (count %d; order not comparable)" % n)
                else:
                    row.update(main="NOT-SEEN (count 0)")
                    if isinstance(ft_map, dict):
                        row["main_first_t_s"] = None
            else:
                row.update(main="UNMEASURED (NS_EXC_CENSUS %s)" % sections["exc_census"])
        elif mm["kind"] == "value":
            row.update(main="SEE-PLACEMENT")
        table.append(row)
    # Order among in-arena (reliable) REACH hits only, in QEMU order.
    inversions = [(a[0], b[0]) for a, b in zip(seq, seq[1:]) if a[1] > b[1]]
    # af0 placement: the value at each ROM row's first in-arena capture.
    placements = {}
    for r in LADDER:
        mm = r["main"]
        if mm and mm["kind"] == "value":
            seen = []
            for rr in LADDER:
                m2 = rr["main"]
                if m2 and m2["kind"] == "reach":
                    hit = main["reach"].get(m2["r24"], {})
                    if not hit.get("reliable"):
                        continue
                    v = (hit.get("fields") or {}).get(mm["cell"])
                    if v is not None:
                        seen.append((rr["name"], "0x%08x" % v, (v & mm["mask"]) == mm["want"]))
            placements[r["name"]] = seen
    # Earliest REACH row (QEMU order) that main missed, could not measure, or saw out of order.
    # WEAK rows are skipped: they neither support nor break the order.
    late = {a[0] for a in inversions}
    first_div = None
    reach_names = {r["name"] for r in LADDER if r["main"] and r["main"]["kind"] == "reach"}
    for row in table:
        if row["qemu"] != "REACHED" or row["name"] not in reach_names or row["main"].startswith("WEAK"):
            continue
        if row["main"].startswith("MISS") or row["main"].startswith("UNMEASURED") or row["name"] in late:
            first_div = row["name"]
            break
    reasons = ["%s: ARMED-NO-REPORT (ARMED line printed, exit report missing; plain SIGTERM without "
               "NS_TERM_DUMP=1 skips exit dumps per #2958?)" % k for k, v in sections.items() if v == "ARMED-NO-REPORT"]
    if first_div and next(t for t in table if t["name"] == first_div)["main"].startswith("UNMEASURED"):
        reasons.append("first unresolved row %s is UNMEASURED" % first_div)
    if not first_div and not inversions and weak:
        reasons.append("%d WEAK row(s) (%s): order not established for them"
                       % (len(weak), ", ".join(w["name"] for w in weak)))
    if reasons:
        verdict = "UNDETERMINED"
    elif first_div or inversions:
        verdict = "DIVERGED-CANDIDATE"
    else:
        verdict = "NO-DIVERGENCE-FOUND"
    first_order = (
        [c for c, _ in sorted(((c, t) for c, t in ft_map.items() if t is not None), key=lambda kv: (kv[1], kv[0]))]
        if isinstance(ft_map, dict) else None
    )
    qsr = ladder.get("saverec", {}).get("depth") or {}
    return {"schema": "qemu-ladder922-compare/2", "arm": arm, "rows": table,
            "weak_rows": weak, "main_order_inversions": inversions,
            "value_placements": placements, "first_divergence": first_div, "verdict": verdict,
            "undetermined_reasons": reasons, "sections": sections,
            "qemu_capture_complete": ladder.get("capture_complete"),
            "verdict_note": "REACH rows come from a sampled latch unless unchained: re-run with "
                            "NS_JIT_NO_CHAIN=1 + NS_M18_REACH (NS_M18_DECODE_TRACE is PPC-only and "
                            "blind to 68k ROM addresses) before calling a DIVERGED-CANDIDATE a "
                            "divergence, and NO-DIVERGENCE-FOUND is the absence of a finding, not "
                            "a certified match",
            "census": {"main_status": sections["exc_census"],
                       "qemu_emu_to_bootdrive": ladder.get("census_emu_to_bootdrive"),
                       "qemu_emu_to_end": ladder.get("census_emu_to_end"),
                       "qemu_windows": ladder.get("census_windows_from_emu_s"),
                       "main_total": main["exc_census"],
                       "main_first_t_s": ft_map,
                       "main_first_order": first_order,
                       "main_windows": main["exc_windows"],
                       "main_program_slots": main["exc_slots"],
                       "qemu_kcall5": ladder.get("kcall5"),
                       "kcall5_comparability": KCALL5_COMPARABILITY,
                       "kcall5_comparability_why": KCALL5_COMPARABILITY_WHY},
            "saverec": {"main_status": sections["saverec"],
                        "qemu_max": qsr.get("max"), "qemu_hist": qsr.get("hist"),
                        "qemu_note": "exact: popcount after each allocation",
                        "main_note": "sampled before exception deliveries: a lower bound",
                        "main": main["saverec"], "main_warn": main["saverec_warn"]}}


COMPARE_RC = {"NO-DIVERGENCE-FOUND": 0, "DIVERGED-CANDIDATE": 1, "UNDETERMINED": 2}


def cmd_compare(a) -> int:
    lpath = Path(a.ladder)
    ladder = json.loads(lpath.read_text())
    # analyze() writes ladder.json next to the run's launch.json; an older ladder.json without
    # iso_sha256 still gets its run's identity this way.
    iso = None
    launch = lpath.parent / "launch.json"
    if not ladder.get("iso_sha256") and launch.is_file():
        try:
            ldata = json.loads(launch.read_text())
        except (OSError, json.JSONDecodeError):
            ldata = None
        if isinstance(ldata, dict):
            val = ldata.get("iso_sha256")
            if isinstance(val, str):
                iso = val
    main = parse_main_log(Path(a.boot_log).read_text(errors="replace").splitlines())
    out = compare(ladder, main, iso)
    text = json.dumps(out, indent=1)
    if a.out:
        Path(a.out).write_text(text)
    print(text)
    return COMPARE_RC.get(out["verdict"], 2)


def _load_compare_weak_rows(path: Path) -> dict[str, dict]:
    """Validate an admitted qemu-ladder922-compare/2 JSON and return weak rows keyed by name."""
    try:
        cmp_data = json.loads(path.read_text())
    except (OSError, json.JSONDecodeError) as e:
        raise ValueError("unreadable or malformed JSON: %s" % e)
    if not isinstance(cmp_data, dict):
        raise ValueError("top-level JSON must be an object")
    if cmp_data.get("schema") != "qemu-ladder922-compare/2":
        raise ValueError("unsupported schema %r" % (cmp_data.get("schema"),))
    arm = cmp_data.get("arm")
    if not isinstance(arm, dict):
        raise ValueError("missing or non-object arm receipt")
    problems = arm.get("problems")
    if problems != []:
        detail = "; ".join(str(p) for p in problems) if isinstance(problems, list) and problems else repr(problems)
        raise ValueError("compare result failed arm admission (%s)" % detail)
    if arm.get("qemu_iso_sha256") != ISO_SHA256:
        raise ValueError("compare arm qemu_iso_sha256=%r does not match pinned 9.2.2 ISO"
                         % (arm.get("qemu_iso_sha256"),))
    rows = cmp_data.get("rows")
    if not isinstance(rows, list) or not all(isinstance(r, dict) and isinstance(r.get("name"), str) for r in rows):
        raise ValueError("rows must be a list of objects with string names")
    weak_rows = cmp_data.get("weak_rows")
    if not isinstance(weak_rows, list):
        raise ValueError("weak_rows must be a list")
    row_main = {r["name"]: r.get("main") if isinstance(r.get("main"), str) else "" for r in rows}
    weak_by_name = {}
    for idx, w in enumerate(weak_rows):
        if not isinstance(w, dict) or not isinstance(w.get("name"), str) or not w["name"]:
            raise ValueError("weak_rows[%d] must be an object with a non-empty string name" % idx)
        obs = w.get("obs")
        if obs is not None and (isinstance(obs, bool) or not isinstance(obs, int)):
            raise ValueError("weak_rows[%d].obs must be an integer or null" % idx)
        name = w["name"]
        weak_by_name[name] = {
            "obs": obs,
            "reason": row_main.get(name) or "WEAK (REGS UNRELIABLE: r24-stale, never seen at an in-arena DR dispatch)",
        }
    return weak_by_name


def cmd_oracle_traj(a) -> int:
    """ss-trajdiff --oracle JSONL: one record per QEMU-reached ROM row, first_seq = QEMU order.
    The R rows here are 68k ROM PCs observed by a DATA read of the opcode (ROMRD), which the
    trajdiff manifest documents; this is not the pcs= PPC exec capture.
    With --compare CMP.json, main-side WEAK rows from that comparison are carried on the matching
    records (main_weak, main_weak_obs, main_weak_reason) and summarized in _meta."""
    ladder = json.loads(Path(a.ladder).read_text())
    weak_by_name = {}
    if getattr(a, "compare", None):
        try:
            weak_by_name = _load_compare_weak_rows(Path(a.compare))
        except ValueError as e:
            print("ERROR: --compare refused: %s" % e, file=sys.stderr)
            return 2
    rows = {r["name"]: r for r in ladder["rows"]}
    recs, armed = [], []
    for r in LADDER:
        if r["qemu"]["kind"] != "romrd":
            continue
        armed.append("0x%08x" % r["main"]["pc"])
        ic = rows[r["name"]]["qemu_ic"]
        if ic is not None:
            rec = {"pc_ss": "0x%08x" % r["main"]["pc"], "pc_qemu": "0x%08x" % r["qemu"]["ea"],
                   "first_seq": None, "hits": 1}
            if r["name"] in weak_by_name:
                w = weak_by_name[r["name"]]
                rec["main_weak"] = True
                rec["main_weak_reason"] = w["reason"]
                if w.get("obs") is not None:
                    rec["main_weak_obs"] = w["obs"]
            recs.append((ic, rec))
    recs.sort(key=lambda x: x[0])
    meta = {"rig": "qemu", "source": "qemu-ladder922 ROMRD (first emulator read "
            "of the 68k opcode; may be a prefetch)", "armed_pcs_ss": armed,
            "armed_count": len(armed), "reached_count": len(recs),
            "rom_delta": "0xafc00000"}
    if getattr(a, "compare", None):
        weak_pcs = [rec["pc_ss"] for _, rec in recs if rec.get("main_weak")]
        meta["main_weak_pcs_ss"] = weak_pcs
        meta["main_weak_count"] = len(weak_pcs)
    with open(a.out, "w") as w:
        w.write(json.dumps({"_meta": meta}) + "\n")
        for i, (_, rec) in enumerate(recs, 1):
            rec["first_seq"] = i
            w.write(json.dumps(rec) + "\n")
    if getattr(a, "compare", None):
        print("wrote %d/%d reached ROM rows (%d main-WEAK) to %s"
              % (len(recs), len(armed), meta["main_weak_count"], a.out))
    else:
        print("wrote %d/%d reached ROM rows to %s" % (len(recs), len(armed), a.out))
    return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)
    b = sub.add_parser("build-plugin")
    b.add_argument("out")
    r = sub.add_parser("run")
    r.add_argument("--out", required=True, help="new run dir; keep it short (QMP socket path limit)")
    r.add_argument("--timeout", type=int, default=90)
    r.add_argument("--frames-to", type=int, default=60)
    r.add_argument("--plugin", help="prebuilt plugin .so (default: build into the run dir)")
    r.add_argument("--iso", help="explicit ISO (default: sheep resolve iso-922); identity still pinned")
    r.add_argument("--qemu", help="qemu-system-ppc binary")
    an = sub.add_parser("analyze")
    an.add_argument("run")
    sub.add_parser("reach-env")
    c = sub.add_parser("compare")
    c.add_argument("ladder")
    c.add_argument("boot_log")
    c.add_argument("--out")
    o = sub.add_parser("oracle-traj")
    o.add_argument("ladder")
    o.add_argument("out")
    o.add_argument("--compare", help="optional compare JSON (qemu-ladder922-compare/2) to carry main-side WEAK rows")
    a = ap.parse_args(argv)
    if a.cmd == "build-plugin":
        return subprocess.run(plugin_build_cmd(Path(a.out))).returncode
    if a.cmd == "reach-env":
        print(reach_env())
        return 0
    return {"run": cmd_run, "analyze": cmd_analyze, "compare": cmd_compare,
            "oracle-traj": cmd_oracle_traj}[a.cmd](a)


if __name__ == "__main__":
    raise SystemExit(main())
