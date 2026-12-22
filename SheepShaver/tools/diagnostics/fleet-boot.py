#!/usr/bin/env python3
# fleet-boot.py -- "fleet boot search" harness for Operation NewSheep HEAVY boots.
#
# Runs a MATRIX of boot configs in parallel across the ss-slot pool, scores each by
# the boot-progress ladder + measured terminal signals, and ranks by furthest-reached.
# This is the parallelized realization of combined-gate / delta-debugging cut-set
# search: a fleet of workers racing boots to see which config gets furthest.
#
# WHEN TO USE:  Reach for this when you need to know WHICH CONFIG GETS FURTHEST,
#               REPRODUCIBLY -- A/B baseline, combined-gate cut-set search, regression
#               check after a change. Rule of thumb: fleet-boot = which config wins.
# WHEN NOT:     Does not read guest cells (no WATCH arming) -- pair with regiondiff or
#               an instrumented boot for cell-level coverage. program_max/ring_lines come
#               back null/0 on a hard SEGV (crash artifact, not a regression signal;
#               check segv:true first). terminal_pc is the last disasm-window PC, not
#               the fault-marked IP -- trust the '>' marker line in the raw boot log.
#
# It is READ-ONLY w.r.t. the guest: it only sets existing gate env vars and passes
# them to ss-slot-boot.sh via --env (SPACE-separated, NEVER semicolons -- the
# semicolon footgun silently drops all but the first gate). No emulator code change,
# no stack-cell seeds.
#
# TRUTH PROTOCOL: every config's score comes from boot-progress.sh + grep of measured
# log signals -- never inference. Same rung != same PC, so we also capture and report
# the ACTUAL terminal PC / park / crash / SEGV signature per config.
#
# Slot protocol: slots are acquired ONLY through ss-slot-boot.sh (atomic mkdir lease).
# We never global-pkill and never touch other agents' slots. Concurrency is capped so a
# co-resident agent keeps free slots; oversized matrices run in WAVES.
#
# Usage:
#   fleet-boot.py [--matrix FILE] [--timeout N] [--max-slots N]
#                 [--json] [--json-out FILE] [--binary PATH] [--slot-boot PATH]
#                 [--label-prefix S] [--reap-when-done] [--ddmin] [-v]
#
#   --matrix FILE     JSON (or YAML if PyYAML is present) file: {"configs":[{label,env},...]}.
#                     `env` is the SPACE-separated gate string for ss-slot-boot.sh --env.
#                     Omit to use the small built-in default matrix.
#   --timeout N       Per-config SIGTERM timeout in seconds (default 45).
#   --max-slots N     Max concurrent boots / slot-pool budget (default 3, cap 8). Keep
#                     LOW when another agent is booting so you don't starve its slots.
#   --json            Emit the machine-readable verdict JSON to stdout (in addition to
#                     the human table on stderr).
#   --json-out FILE   Also write the verdict JSON to FILE.
#   --binary PATH     Emulator binary (default: NS_SLOT_BINARY, else the built binary
#                     next to the resolved ss-slot-boot.sh, else auto-search the repo).
#   --slot-boot PATH  ss-slot-boot.sh path (default: alongside this script).
#   --label-prefix S  Prefix added to every config label in the lease (default "fleet").
#   --reap-when-done  Run ss-reap.sh (lease-aware, never by-name) for stale leases at end.
#   --ddmin           Print the ddmin (Zeller delta-debugging) guided-search plan for the
#                     current matrix and exit WITHOUT booting (minimal impl / doc stub;
#                     see README-fleet-boot.md "Guided search").
#   -v/--verbose      Stream per-config launch/finish lines to stderr.
#
# Output: a ranked table (furthest-reached first) on stderr, and -- with --json --
# a JSON verdict on stdout:
#   {"configs":[{label,env,rung,rung_name,terminal_pc,terminal_kind,program_max,
#                dr68k,ring_lines,exit_status,boot_log}], "winner":..., "ranking":[...]}
#
# Exit status: 0 if at least one config booted and was scored; 1 on setup error
# (no binary, bad matrix); 2 if every launch failed to acquire a slot.
#
# See SheepShaver/tools/README-fleet-boot.md for the full guide, and
# SheepShaver/tools/README-slots.md for the slot protocol it builds on.

import argparse
import concurrent.futures
import functools
import json
import os
import re
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
PROFILE_CPP = os.path.abspath(os.path.join(HERE, "..", "src", "machine",
                                            "machine_profile.cpp"))

# ---------------------------------------------------------------------------
# Built-in default matrix.
# The HEAVY 8-gate baseline (the canonical #101 park config) vs a couple of
# single-variable variants. `env` is SPACE-separated -- NEVER semicolons.
# ---------------------------------------------------------------------------
HEAVY_8GATE = ("NS_M18_TRAMPOLINE=1 NS_M18_NK_SUPERVISOR=1 NS_M18_PAGED_MMU=1 "
               "NS_M18_LIVE_KDP=1 NS_NW_PIC=1 NS_NW_HOST_IRQ=1 "
               "NS_NW_IRQ_CONSUME=1 NS_M18_HEAVY_68K=1")

DEFAULT_MATRIX = {
    "configs": [
        {"label": "heavy-8gate-baseline", "env": HEAVY_8GATE},
        {"label": "heavy-8gate+nrlib-pef-finalize",
         "env": HEAVY_8GATE + " NS_M18_NRLIB_PEF_FINALIZE=1"},
        {"label": "heavy-8gate-light-contingency",
         # NewWorld defaults to HEAVY when the selector is absent. LIGHT must be
         # requested explicitly or this A/B silently compares HEAVY against HEAVY.
         "env": HEAVY_8GATE.replace("NS_M18_HEAVY_68K=1",
                                     "NS_M18_HEAVY_68K=0")},
    ]
}

# Terminal-PC signatures we know how to name (TRUTH PROTOCOL: report the ACTUAL one).
KNOWN_TERMINALS = {
    "68067ed4": "park-#101-dsCoreErr-spin",   # CFM/$ABE9 park
    "6806e2c0": "crash-6806e2c0",
}
PC_RE = re.compile(r"0x(68[0-9a-f]{6})")


# ---------------------------------------------------------------------------
# Binary / tool resolution
# ---------------------------------------------------------------------------
def resolve_slot_boot(arg):
    if arg:
        return os.path.abspath(arg)
    cand = os.path.join(HERE, "core/ss-slot-boot.sh")
    if os.path.exists(cand):
        return cand
    sys.exit("fleet-boot: ss-slot-boot.sh not found next to script; pass --slot-boot")


def resolve_binary(arg, slot_boot):
    """Pick a built SheepShaver binary. A fresh worktree has NO built binary of its
    own; fall back to any sibling worktree/repo that does."""
    def ok(p):
        return p and os.path.isfile(p) and os.access(p, os.X_OK)

    if arg:
        p = os.path.abspath(arg)
        if not ok(p):
            sys.exit(f"fleet-boot: --binary {p} is not an executable file")
        return p
    env = os.environ.get("NS_SLOT_BINARY")
    if ok(env):
        return env
    # Next to the resolved ss-slot-boot.sh (or SheepShaver/ above tools/).
    for parent in (os.path.dirname(slot_boot), HERE):
        local = os.path.abspath(os.path.join(parent, "..", "src", "Unix", "SheepShaver"))
        if ok(local):
            return local
    # Auto-search: this worktree's own tree first, then sibling git worktrees.
    roots = []
    repo = os.path.abspath(os.path.join(HERE, "..", ".."))
    roots.append(repo)
    parent = os.path.dirname(repo)
    try:
        for d in os.listdir(parent):
            roots.append(os.path.join(parent, d))
    except OSError:
        pass
    for r in roots:
        cand = os.path.join(r, "SheepShaver", "src", "Unix", "SheepShaver")
        if ok(cand):
            return cand
    sys.exit("fleet-boot: no built SheepShaver binary found; build it or pass --binary "
             "(a fresh worktree has none of its own -- point at the main checkout's build)")


def read_slot_base_env(slot_boot):
    """Ask ss-slot-boot.sh for its authoritative resolved default environment.

    Source-text scraping broke when the wrapper factored its literal defaults into
    ENV_DEFAULTS_CONST.  --print-resolved is the wrapper's supported, read-only config
    API and deliberately works without a built emulator.
    """
    try:
        proc = subprocess.run(
            [slot_boot, "--print-resolved"], capture_output=True, text=True, check=False
        )
        if proc.returncode == 0:
            for line in proc.stdout.splitlines():
                if line.startswith("env_defaults="):
                    return line.split("=", 1)[1].strip()
    except OSError:
        pass
    return ""


def load_matrix(path):
    if not path:
        return DEFAULT_MATRIX
    with open(path) as f:
        raw = f.read()
    data = None
    if path.endswith((".yaml", ".yml")):
        try:
            import yaml
            data = yaml.safe_load(raw)
        except ImportError:
            sys.exit("fleet-boot: PyYAML not installed; convert the matrix to JSON")
    else:
        data = json.loads(raw)
    if not isinstance(data, dict) or "configs" not in data:
        sys.exit("fleet-boot: matrix must be an object with a 'configs' list")
    for c in data["configs"]:
        if "label" not in c or "env" not in c:
            sys.exit("fleet-boot: each config needs 'label' and 'env'")
        if ";" in c["env"]:
            sys.exit(f"fleet-boot: config '{c['label']}' env contains ';' -- gate strings "
                     "are SPACE-separated; a ';' silently drops all but the first gate")
    return data


# ---------------------------------------------------------------------------
# In-process slot pool: hands each concurrent worker a DISTINCT slot number so we
# never self-collide through the wrapper's auto-pick reclaim race. Seeded with the
# slots that are unlocked at start, capped at max_slots. A slot deferred as
# externally-busy is re-offered after a backoff.
# ---------------------------------------------------------------------------
import queue as _queue
import threading as _threading


class SlotPool:
    def __init__(self, slots):
        self._q = _queue.Queue()
        for s in slots:
            self._q.put(s)

    def get(self):
        return self._q.get()

    def put(self, s):
        self._q.put(s)

    def defer(self, s, delay):
        # Re-offer this slot after `delay` seconds (it was externally busy).
        t = _threading.Timer(delay, lambda: self._q.put(s))
        t.daemon = True
        t.start()


def free_slots_at_start(max_slot=7):
    free = []
    for n in range(max_slot + 1):
        if not os.path.isdir(f"/tmp/ss-slots/slot{n}/lock"):
            free.append(n)
    return free


# ---------------------------------------------------------------------------
# Boot one config through ss-slot-boot.sh, then score it.
# ---------------------------------------------------------------------------
def run_one(cfg, opts, slot_pool):
    """Boot one config. We pop an EXPLICIT slot number from slot_pool and pass
    --slot N, rather than letting the wrapper pick. This sidesteps a TOCTOU race in
    ss-slot-boot.sh's stale-lease reclaim path where two simultaneous *auto-pick*
    invocations can both land on slot0 (observed 2026-07-02). By handing each worker
    a distinct slot we guarantee no self-collision; an externally-held slot is
    detected ("busy") and we try the next candidate."""
    label = f"{opts.label_prefix}-{cfg['label']}"
    started = time.time()
    attempts, out, rc = 0, "", None
    slot = None
    while attempts < opts.acquire_retries:
        attempts += 1
        slot = slot_pool.get()  # blocks until a candidate slot is free in-process
        cmd = [opts.slot_boot, "--label", label, "--timeout", str(opts.timeout),
               "--binary", opts.binary, "--slot", str(slot), "--env", cfg["env"],
               "--test-boot"]  # #3741 diagnostic boot: host clipboard sharing off
        proc = subprocess.run(cmd, capture_output=True, text=True)
        out = proc.stdout + proc.stderr
        rc = proc.returncode
        busy = ("is busy" in out) or ("no free slot" in out)
        if busy and attempts < opts.acquire_retries:
            # This slot is held by someone else (co-resident agent). Drop it from the
            # pool for a bit, back off, and retry with a different candidate.
            slot_pool.defer(slot, opts.acquire_backoff)
            slot = None
            if opts.verbose:
                print(f"[fleet] {cfg['label']}: slot busy (attempt {attempts}), "
                      f"backing off {opts.acquire_backoff}s", file=sys.stderr)
            time.sleep(opts.acquire_backoff)
            continue
        break
    if slot is not None:
        slot_pool.put(slot)  # return the slot to the pool for the next config
    elapsed = time.time() - started

    m = re.search(
        r"SLOT=(\S+) RUNDIR=(\S+) EXIT=(\S+) TIMED_OUT=([01]) LOG=(\S+) DIAG=(\S+)",
        out,
    )
    if not m:
        return {"label": cfg["label"], "env": cfg["env"], "ok": False,
                "error": "no SLOT= line (slot never acquired?)",
                "raw": out.strip()[-400:], "elapsed": round(elapsed, 1)}
    slot, rundir, exit_status, timed_out, boot_log, diag_log = m.groups()
    res = score(boot_log, opts.boot_progress)
    mismatches = requested_policy_mismatches(cfg["env"], res)
    if mismatches:
        res["config_verified"] = False
        res["config_mismatches"] = mismatches
    res.update({"label": cfg["label"], "env": cfg["env"], "ok": True,
                "slot": slot, "exit_status": exit_status, "timed_out": timed_out == "1",
                "boot_log": boot_log,
                "diag_log": diag_log, "elapsed": round(elapsed, 1)})
    if opts.verbose:
        print(f"[fleet] {cfg['label']}: slot{slot} -> L{res['rung']} "
              f"{res['terminal_kind']} ({res['ring_lines']} ring, {elapsed:.0f}s)",
              file=sys.stderr)
    return res


def _cnt(log_text, pat):
    return len(re.findall(pat, log_text))


def _resolved_tag(name):
    if name.startswith("NS_M18_"):
        return name[7:]
    if name.startswith("NS_NW_"):
        return name[6:]
    if name.startswith("NS_"):
        return name[3:]
    return name


@functools.lru_cache(maxsize=1)
def expected_resolved_tags():
    """Read the executable C++ graduated-selector catalog and return CONFIG-FP tags.

    The catalog is the project-wide authority.  Failure to locate or parse it returns
    an empty set, which makes configuration verification fail closed.
    """
    try:
        with open(PROFILE_CPP, errors="replace") as source:
            text = source.read()
    except OSError:
        return frozenset()
    match = re.search(r"k_graduated_gates\[\]\s*=\s*\{(.*?)\n\};", text, re.DOTALL)
    if not match:
        return frozenset()
    names = re.findall(r'"(NS_[A-Z0-9_]+)"', match.group(1))
    tags = [_resolved_tag(name) for name in names]
    if not names or len(tags) != len(set(tags)):
        return frozenset()
    return frozenset(tags)


def resolved_policy_complete(score_result):
    expected = expected_resolved_tags()
    resolved = score_result.get("resolved_policy") or {}
    return bool(expected and set(resolved) == expected and
                score_result.get("resolved_profile") == "newworld" and
                score_result.get("resolved_68k") in ("heavy", "light") and
                score_result.get("config_verified"))


def requested_policy_mismatches(env_text, score_result):
    """Cross-check explicit graduated-selector inputs against CONFIG-FP output.

    Non-catalog diagnostic variables are intentionally ignored.  The complete
    resolved_policy map still records omitted catalog selectors, including those
    that NewWorld defaults on.
    """
    expected_tags = expected_resolved_tags()
    resolved = score_result.get("resolved_policy") or {}
    profile = score_result.get("resolved_profile")
    path68k = score_result.get("resolved_68k")
    missing = sorted(expected_tags - set(resolved))
    extra = sorted(set(resolved) - expected_tags)
    if not expected_tags:
        return ["graduated-selector-catalog-unavailable"]
    if (missing or extra or profile != "newworld" or path68k not in ("heavy", "light") or
            not score_result.get("config_verified")):
        mismatches = list(score_result.get("config_mismatches") or [])
        missing_msg = "resolved-policy-missing=" + ",".join(missing) if missing else None
        extra_msg = "resolved-policy-extra=" + ",".join(extra) if extra else None
        if missing_msg and missing_msg not in mismatches:
            mismatches.append(missing_msg)
        if extra_msg and extra_msg not in mismatches:
            mismatches.append(extra_msg)
        if profile != "newworld":
            profile_msg = f"unexpected-profile={profile}"
            if profile_msg not in mismatches:
                mismatches.append(profile_msg)
        if path68k not in ("heavy", "light"):
            path_msg = f"unexpected-68k={path68k}"
            if path_msg not in mismatches:
                mismatches.append(path_msg)
        return mismatches or ["missing-or-malformed-CONFIG-FP"]
    mismatches = []
    explicit = {}
    for token in env_text.split():
        if "=" not in token:
            continue
        name, value = token.split("=", 1)
        explicit[name] = value
    for name, value in explicit.items():
        tag = _resolved_tag(name)
        if tag in expected_tags and tag not in resolved:
            mismatches.append(f"{name}:missing-from-resolved-policy")
        elif tag in resolved:
            expected = 0 if value == "0" or (value == "" and profile != "newworld") else 1
            if resolved[tag] != expected:
                mismatches.append(f"{name}:requested={expected},resolved={resolved[tag]}")
        elif name == "NS_M18_HEAVY_68K" and score_result.get("resolved_68k") != "n/a":
            force_heavy = profile == "newworld" and explicit.get("NS_M18_LIGHT_68K") == "0"
            if force_heavy:
                expected = "heavy"
            elif value == "0" or (value == "" and profile != "newworld"):
                expected = "light"
            else:
                expected = "heavy"
            if score_result.get("resolved_68k") != expected:
                mismatches.append(
                    f"{name}:requested={expected},resolved={score_result.get('resolved_68k')}"
                )
    has_68k_request = ("NS_M18_HEAVY_68K" in explicit or
                       "NS_M18_LIGHT_68K" in explicit)
    if has_68k_request and score_result.get("resolved_68k") == "n/a":
        mismatches.append("68k-policy-unobservable")
    elif (profile == "newworld" and explicit.get("NS_M18_LIGHT_68K") == "0" and
          score_result.get("resolved_68k") != "heavy"):
        mismatches.append(
            "NS_M18_LIGHT_68K:requested=force-heavy,resolved="
            + str(score_result.get("resolved_68k"))
        )
    return mismatches


def score(boot_log, boot_progress):
    """Score a finished boot. Rung from boot-progress.sh (authoritative ladder);
    everything else from direct grep of measured log signals."""
    out = {"rung": 0, "rung_name": "L0 (unscored)", "terminal_pc": None,
           "terminal_kind": "unknown", "program_max": None, "dr68k": 0,
           "ring_lines": 0, "park_hits": 0, "segv": 0,
           "config_fp": None, "resolved_policy": None, "resolved_profile": None,
           "resolved_68k": None, "config_verified": False, "config_mismatches": []}
    try:
        with open(boot_log, errors="replace") as f:
            text = f.read()
    except OSError:
        out["terminal_kind"] = "no-log"
        return out

    # Configuration identity is measured from the emulator's resolved policy, not
    # inferred from the input token list.  In particular, omitting a graduated
    # selector on NewWorld leaves it ON.  Keep the complete fingerprint and parsed
    # selector map with every score so minimizer candidates cannot be mistaken for
    # explicit off arms.
    fp_lines = re.findall(r"^\s*CONFIG-FP:\s*(.+)$", text, re.MULTILINE)
    if fp_lines:
        fp = re.sub(r"\s+", " ", fp_lines[-1].strip())
        resolved_match = re.search(r"(?:^|\s)resolved=([^\s]+)(?:\s|$)", fp)
        profile_match = re.search(r"(?:^|\s)profile=([^\s]+)(?:\s|$)", fp)
        path68k_match = re.search(r"(?:^|\s)68k=([^\s]+)(?:\s|$)", fp)
        if resolved_match and profile_match and path68k_match:
            pairs = resolved_match.group(1).split(",")
            resolved = {}
            valid = True
            for pair in pairs:
                match = re.fullmatch(r"([A-Z0-9_]+)=([01])", pair)
                if not match or match.group(1) in resolved:
                    valid = False
                    break
                resolved[match.group(1)] = int(match.group(2))
            expected = expected_resolved_tags()
            actual = set(resolved)
            if valid:
                out["config_fp"] = fp
                out["resolved_policy"] = resolved
                out["resolved_profile"] = profile_match.group(1)
                out["resolved_68k"] = path68k_match.group(1)
            if (valid and expected and actual == expected and
                    profile_match.group(1) == "newworld" and
                    path68k_match.group(1) in ("heavy", "light")):
                out["config_verified"] = True
            elif valid:
                missing = sorted(expected - actual)
                extra = sorted(actual - expected)
                if not expected:
                    out["config_mismatches"].append(
                        "graduated-selector-catalog-unavailable"
                    )
                if missing:
                    out["config_mismatches"].append(
                        "resolved-policy-missing=" + ",".join(missing)
                    )
                if extra:
                    out["config_mismatches"].append(
                        "resolved-policy-extra=" + ",".join(extra)
                    )
                if profile_match.group(1) != "newworld":
                    out["config_mismatches"].append(
                        "unexpected-profile=" + profile_match.group(1)
                    )
                if path68k_match.group(1) not in ("heavy", "light"):
                    out["config_mismatches"].append(
                        "unexpected-68k=" + path68k_match.group(1)
                    )

    # Rung: authoritative from boot-progress.sh.
    try:
        bp = subprocess.run([boot_progress, boot_log], capture_output=True, text=True)
        mm = re.search(r"BOOT-PROGRESS:\s*L(\d+)\s*[-—]+\s*(.*)", bp.stdout)
        if mm:
            out["rung"] = int(mm.group(1))
            out["rung_name"] = f"L{mm.group(1)} {mm.group(2).strip()}"
    except OSError:
        pass

    # Measured signals (direct grep -- TRUTH PROTOCOL).
    pm = re.findall(r"program_max=(\d+)", text)
    if pm:
        out["program_max"] = max(int(x) for x in pm)
    out["dr68k"] = 1 if re.search(r"dr68k=1|\[DR68K\] first instruction", text) else 0
    out["ring_lines"] = _cnt(text, r"\[RING|\[HB ")
    out["segv"] = _cnt(text, r"\[SEGV\]|SIGSEGV")
    # Park hits: 0x68067ed4 outside the fix/canary banner lines (matches boot-progress.sh).
    park = [ln for ln in text.splitlines() if "68067ed4" in ln
            and not re.search(r"\[NRLIB-PEF-FINALIZE\]|\[CFM-CANARY|PARK-CLEAR past|BOOT-PROGRESS", ln)]
    out["park_hits"] = len(park)

    # Terminal PC: the last 0x68xxxxxx address seen (progress proxy within a rung).
    pcs = PC_RE.findall(text)
    if pcs:
        last = pcs[-1]
        out["terminal_pc"] = "0x" + last
        out["terminal_kind"] = KNOWN_TERMINALS.get(last, "0x" + last)
    if out["segv"]:
        out["terminal_kind"] = "SEGV"
    elif out["park_hits"] > 0 and out["terminal_kind"] not in ("SEGV",):
        # Confirm the #101 park classification when the park signal is present.
        if out["terminal_pc"] is None or out["terminal_pc"] == "0x68067ed4":
            out["terminal_kind"] = "park-#101-dsCoreErr-spin"
    return out


# ---------------------------------------------------------------------------
# Ranking: furthest-reached first.
#   (rung desc, then ring_lines desc, then program_max desc, then terminal_pc desc)
# terminal_pc as a hex int is a within-rung progress proxy (higher = further into the
# spin/startup path). It is a tiebreak only -- never overrides the ladder rung.
# ---------------------------------------------------------------------------
def rank_key(r):
    if not r.get("ok") or not r.get("config_verified"):
        return (-1, 0, 0, 0)
    pc_int = int(r["terminal_pc"], 16) if r.get("terminal_pc") else 0
    return (r["rung"], r["ring_lines"], (r["program_max"] or 0), pc_int)


def print_table(results):
    ranked = sorted(results, key=rank_key, reverse=True)
    w = max((len(r["label"]) for r in ranked), default=10)
    print("", file=sys.stderr)
    print("FLEET-BOOT ranked results (furthest-reached first):", file=sys.stderr)
    hdr = f"  {'#':>2}  {'label':<{w}}  {'rung':<4}  {'terminal':<26}  "\
          f"{'pmax':>4}  {'ring':>5}  {'exit':>4}  {'t(s)':>5}"
    print(hdr, file=sys.stderr)
    print("  " + "-" * (len(hdr) - 2), file=sys.stderr)
    for i, r in enumerate(ranked, 1):
        if not r.get("ok"):
            print(f"  {i:>2}  {r['label']:<{w}}  {'--':<4}  "
                  f"{('FAILED: ' + r.get('error', '?')):<26}", file=sys.stderr)
            continue
        if not r.get("config_verified"):
            reason = ",".join(r.get("config_mismatches") or [])
            print(f"  {i:>2}  {r['label']:<{w}}  {'--':<4}  "
                  f"{('UNVERIFIED CONFIG: ' + reason):<26}", file=sys.stderr)
            continue
        print(f"  {i:>2}  {r['label']:<{w}}  L{r['rung']:<3}  "
              f"{r['terminal_kind']:<26}  {str(r['program_max'] or '-'):>4}  "
              f"{r['ring_lines']:>5}  {str(r['exit_status']):>4}  "
              f"{r['elapsed']:>5.0f}", file=sys.stderr)
    print("", file=sys.stderr)
    for r in ranked:
        if r.get("ok"):
            print(f"  log[{r['label']}]: {r['boot_log']}", file=sys.stderr)
    return ranked


def to_json(ranked):
    def clean(r):
        keys = ["label", "env", "rung", "rung_name", "terminal_pc", "terminal_kind",
                "program_max", "dr68k", "ring_lines", "park_hits", "segv",
                "exit_status", "boot_log", "elapsed", "ok", "config_fp",
                "resolved_policy", "resolved_profile", "resolved_68k",
                "config_verified", "config_mismatches"]
        d = {k: r.get(k) for k in keys}
        if not r.get("ok"):
            d["error"] = r.get("error")
        return d
    scored = [r for r in ranked if r.get("ok") and r.get("config_verified")]
    winner = scored[0]["label"] if scored else None
    return {"configs": [clean(r) for r in ranked],
            "winner": winner,
            "ranking": [r["label"] for r in ranked]}


# ---------------------------------------------------------------------------
# ddmin guided-search PLAN (round-1 stub, kept for --ddmin-plan / back-compat).
# Given the gate set of the FIRST config as the full set, emit the first round of
# Zeller ddmin subset/complement matrices for a human/driver to boot manually.
# The wired RECURSION lives in ddmin_recurse() below (use --ddmin + a predicate).
# ---------------------------------------------------------------------------
def ddmin_plan(matrix):
    base = matrix["configs"][0]["env"].split()
    n = 2
    rounds = []
    gates = base
    subsets = [gates[i::n] for i in range(n)]
    for i, s in enumerate(subsets):
        rounds.append({"label": f"ddmin-subset-{i}", "env": " ".join(s)})
    for i, s in enumerate(subsets):
        comp = [g for g in gates if g not in s]
        rounds.append({"label": f"ddmin-complement-{i}", "env": " ".join(comp)})
    return {
        "candidate_semantics": "delta-over-slot-and-machine-defaults",
        "configs": rounds,
    }


# ---------------------------------------------------------------------------
# Terminal SIGNATURE: the same-reason key. TRUTH PROTOCOL / construct-validity --
# two configs can reach the SAME rung for DIFFERENT reasons (e.g. an L4-SEGV crash
# vs a genuine L4 advance). ddmin must only accept a subset that reproduces the
# reference's terminal signature, not merely its rung number. terminal_kind already
# folds the crash/park/named-PC classification (score() sets it to "SEGV" on a fault,
# "park-#101-dsCoreErr-spin" at the park, or the raw "0x68xxxxxx" otherwise), so it
# is our canonical categorical same-reason key; segv is carried explicitly too.
# ---------------------------------------------------------------------------
def result_signature(res):
    """Canonical same-reason terminal signature of a scored boot, or None if the
    boot did not score. Compared by terminal_kind + crash-ness (segv); rung is the
    ladder floor the signature was observed at."""
    if not res or not res.get("ok"):
        return None
    return {
        "terminal_kind": res.get("terminal_kind"),
        "segv": bool(res.get("segv")),
        "rung": res.get("rung"),
        "terminal_pc": res.get("terminal_pc"),
    }


def signature_matches(ref, res):
    """Does `res` reproduce reference signature `ref`? Same-reason == identical
    terminal_kind AND identical crash-ness. (rung is enforced separately via the
    target-rung floor.) A None ref means 'no same-reason constraint'."""
    if ref is None:
        return True
    if not res or not res.get("ok"):
        return False
    if res.get("terminal_kind") != ref.get("terminal_kind"):
        return False
    if bool(res.get("segv")) != bool(ref.get("segv")):
        return False
    return True


# ---------------------------------------------------------------------------
# Predicate: does a scored boot result reach the declared target? This is applied
# to each config's JSON verdict (rung + terminal SIGNATURE) -- measured, never
# inferred. "reaches target" is the ddmin "still interesting" property we preserve
# while minimizing the gate set (Zeller ddmin: minimal jointly-sufficient subset).
#
# CONSTRUCT-VALIDITY GUARD: a bare --target-rung R is NOT same-reason aware on its
# own (a crash can score rung>=R for a different reason). So the predicate REQUIRES
# a same-reason key: an explicit --target-terminal / --target-signature, or the
# reference signature ddmin captures from the full-gate boot. With no same-reason
# key at all, the predicate is UNSAFE and refuses to pass -- ddmin always supplies
# the reference, so this only bites a misconfigured direct call.
# ---------------------------------------------------------------------------
def make_predicate(opts, reference_sig=None):
    want_rung = opts.target_rung
    want_pc = (opts.target_terminal or "").lower().replace("0x", "") or None
    want_kind = getattr(opts, "target_signature", None) or (
        reference_sig.get("terminal_kind") if reference_sig else None)
    want_segv = reference_sig.get("segv") if reference_sig else None
    has_same_reason_key = (want_pc is not None) or (want_kind is not None)

    def reaches(res):
        if not res or not res.get("ok"):
            return False
        # (a) ladder floor.
        if want_rung is not None and (res.get("rung") or 0) < want_rung:
            return False
        # (b) construct-validity: without any same-reason key a rung-only target is
        #     unsafe -- refuse rather than accept a possibly-different-reason boot.
        if not has_same_reason_key:
            return False
        # (c) explicit terminal-PC pin.
        if want_pc is not None:
            tp = (res.get("terminal_pc") or "").lower().replace("0x", "")
            if want_pc not in tp:
                return False
        # (d) same-reason terminal kind (+ crash-ness when a reference is present).
        if want_kind is not None and res.get("terminal_kind") != want_kind:
            return False
        if want_segv is not None and bool(res.get("segv")) != bool(want_segv):
            return False
        return True
    return reaches


def _split(lst, n):
    """Partition lst into n near-equal contiguous chunks."""
    n = min(n, len(lst))
    k, m = divmod(len(lst), n)
    return [lst[i * k + min(i, m):(i + 1) * k + min(i + 1, m)] for i in range(n)]


class _BudgetExceeded(Exception):
    pass


def ddmin_recurse(full_gates, boot_many, predicate_factory, max_boots, verbose=False):
    """Zeller (ESEC/FSE 1999) delta-debugging recursion, wired to live boots and
    PARALLELIZED across each round.

    boot_many(list_of_gate_lists) -> list_of_scored_result_dicts (booted CONCURRENTLY
    across the slot pool, order-aligned with the input). predicate_factory(reference_sig)
    -> predicate(result)->bool. Returns
      (minimal_gates, trace, boots_used, note, reference_sig, converged).

    SAME-REASON: the full-gate boot (round 0, one boot) establishes the reference
    terminal signature; the predicate then requires every accepted subset to reproduce
    that signature (not merely the rung). PARALLELISM: ddmin is sequential ACROSS rounds
    but the subset/complement candidates WITHIN a round are independent, so each round is
    one parallel batch -- wall-clock ~ (rounds x timeout), not (total-boots x timeout).

    Precondition: the full set reaches the target (else nothing to minimize). Results
    are memoized by gate frozenset; a boot budget bounds the search (best-effort,
    converged=False, on exhaustion)."""
    cache = {}    # frozenset(gates) -> bool (reaches target)
    resmap = {}   # frozenset(gates) -> scored result
    trace = []
    boots = [0]
    ref = {"sig": None, "pred": None}
    budget_hit = [False]

    def _record(sub, res):
        key = frozenset(sub)
        if ref["pred"] is None:
            # First boot in the whole run = the full set = the reference.
            ref["sig"] = result_signature(res)
            ref["pred"] = predicate_factory(ref["sig"])
        # A candidate without the emulator-produced resolved CONFIG-FP is not
        # evidence.  Input-token deletion is only a delta operation: on NewWorld,
        # an omitted graduated selector remains enabled by machine policy.
        ok = bool(resolved_policy_complete(res) and ref["pred"](res))
        cache[key] = ok
        resmap[key] = res
        trace.append({"gates": list(sub), "n_gates": len(sub), "reaches_target": ok,
                      "rung": res.get("rung"), "terminal_kind": res.get("terminal_kind"),
                      "segv": bool(res.get("segv")), "boot_log": res.get("boot_log"),
                      "config_fp": res.get("config_fp"),
                      "resolved_policy": res.get("resolved_policy"),
                      "config_verified": bool(res.get("config_verified"))})
        if verbose:
            print(f"[ddmin] {len(sub)} gate(s) -> "
                  f"{'REACHES' if ok else 'misses'} target "
                  f"(L{res.get('rung')}, {res.get('terminal_kind')})", file=sys.stderr)
        return ok

    def _batch(subs):
        """Boot the uncached candidates in `subs` as ONE parallel batch, honoring the
        boot budget. Raises _BudgetExceeded (after recording what fit) when the budget
        truncates the batch."""
        pending, seen = [], set()
        for s in subs:
            k = frozenset(s)
            if not s or k in cache or k in seen:
                continue
            seen.add(k)
            pending.append(list(s))
        if not pending:
            return
        allowed = max_boots - boots[0]
        if allowed <= 0:
            raise _BudgetExceeded()
        truncated = len(pending) > allowed
        to_boot = pending[:allowed]
        if verbose:
            print(f"[ddmin] round batch: {len(to_boot)} boot(s) in parallel"
                  + (" (budget-truncated)" if truncated else ""), file=sys.stderr)
        results = boot_many(to_boot)
        boots[0] += len(to_boot)
        for sub, res in zip(to_boot, results):
            _record(sub, res)
        if truncated:
            budget_hit[0] = True
            raise _BudgetExceeded()

    def hit(sub):
        return cache.get(frozenset(sub), False)

    try:
        # Round 0: full set alone -> establishes the reference signature.
        _batch([full_gates])
        if not hit(full_gates):
            return (list(full_gates), trace, boots[0],
                    "full gate set does NOT reach target -- nothing to minimize",
                    ref["sig"], False)
        gates = list(full_gates)
        n = 2
        while len(gates) >= 2:
            subsets = [s for s in _split(gates, n) if s]
            # (1) Parallel: test all subsets; recurse into the first that reaches (n=2).
            _batch(subsets)
            picked = next((s for s in subsets if hit(s)), None)
            if picked is not None:
                gates, n = picked, 2
                continue
            # (2) Parallel: test all complements; recurse into the first that reaches.
            comps = [[g for g in gates if g not in s] for s in subsets]
            _batch(comps)
            picked = next((c for c in comps if c and hit(c)), None)
            if picked is not None:
                gates, n = picked, max(n - 1, 2)
                continue
            # (3) Increase granularity, or stop if already maximal.
            if n >= len(gates):
                break
            n = min(len(gates), 2 * n)
        return (gates, trace, boots[0], "converged", ref["sig"], True)
    except _BudgetExceeded:
        # Best-effort: smallest tested subset that ACTUALLY reached target (validated).
        winners = [list(k) for k, ok in cache.items() if ok]
        best = min(winners, key=len) if winners else list(full_gates)
        best = [g for g in full_gates if g in set(best)]  # stable gate order
        return (best, trace, boots[0],
                f"boot budget ({max_boots}) exhausted -- best-effort smallest VALIDATED "
                f"reaching subset ({len(best)} gates); NOT proven minimal, raise "
                f"--max-boots to converge", ref["sig"], False)


# ---------------------------------------------------------------------------
# Boot runtime: resolve the slot wrapper + binary + boot-progress, build the slot
# pool, and hand back a boot_fn(gate_list)->scored-result closure. Shared by the
# normal matrix path and the ddmin recursion.
# ---------------------------------------------------------------------------
def setup_boot_runtime(opts):
    opts.slot_boot = resolve_slot_boot(opts.slot_boot)
    opts.binary = resolve_binary(opts.binary, opts.slot_boot)
    opts.boot_progress = os.path.join(os.path.dirname(opts.slot_boot), "boot-progress.sh")
    if not os.path.exists(opts.boot_progress):
        opts.boot_progress = os.path.join(HERE, "diagnostics", "boot-progress.sh")
    if not os.path.exists(opts.boot_progress):
        sys.exit(f"fleet-boot: boot-progress.sh not found at {opts.boot_progress}")
    max_slots = max(1, min(opts.max_slots, 8))
    free = free_slots_at_start()
    if not free:
        sys.exit("fleet-boot: no free slots at start (0..7 all locked) — run ss-reap.sh "
                 "or wait for a co-resident agent")
    pool_slots = free[:max_slots]
    slot_pool = SlotPool(pool_slots)
    return pool_slots, slot_pool


def main():
    ap = argparse.ArgumentParser(description="Fleet boot search over the ss-slot pool.")
    ap.add_argument("--matrix")
    ap.add_argument("--timeout", type=int, default=45)
    ap.add_argument("--max-slots", type=int, default=3)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--json-out")
    ap.add_argument("--binary")
    ap.add_argument("--slot-boot")
    ap.add_argument("--label-prefix", default="fleet")
    ap.add_argument("--reap-when-done", action="store_true")
    ap.add_argument("--ddmin", action="store_true",
                    help="Zeller ddmin: with a --target-* predicate, RECURSE on the "
                         "failing partition to the minimal jointly-sufficient gate set; "
                         "without one, print the round-1 plan (back-compat).")
    ap.add_argument("--ddmin-plan", action="store_true",
                    help="Force the old round-1 plan print (never boot), even with a predicate.")
    ap.add_argument("--target-rung", type=int,
                    help="ddmin predicate: 'reaches rung >= R' (from boot-progress.sh). "
                         "NOT same-reason on its own -- ddmin ANDs in the full-gate boot's "
                         "terminal signature so a same-rung-but-different-reason (e.g. crash) "
                         "boot does NOT count. Pin explicitly with --target-signature.")
    ap.add_argument("--target-terminal",
                    help="ddmin predicate: terminal PC contains this hex (e.g. 68067ed4).")
    ap.add_argument("--target-signature",
                    help="ddmin same-reason key: require this exact terminal_kind (e.g. "
                         "'SEGV', 'park-#101-dsCoreErr-spin'). Overrides the auto-captured "
                         "reference kind. A minimized subset must reproduce it.")
    ap.add_argument("--max-boots", type=int, default=64,
                    help="ddmin boot budget safety cap (default 64). Rounds run in PARALLEL, "
                         "so wall-clock ~= rounds x timeout, not boots x timeout.")
    ap.add_argument("--acquire-retries", type=int, default=6)
    ap.add_argument("--acquire-backoff", type=float, default=8.0)
    ap.add_argument("-v", "--verbose", action="store_true")
    opts = ap.parse_args()

    matrix = load_matrix(opts.matrix)
    has_predicate = (opts.target_rung is not None or opts.target_terminal
                     or opts.target_signature)

    # --- ddmin: plan-only (no predicate, or forced) vs wired recursion (with predicate)
    if opts.ddmin and (opts.ddmin_plan or not has_predicate):
        plan = ddmin_plan(matrix)
        print(json.dumps(plan, indent=2))
        print("\n# ddmin ROUND-1 PLAN (no predicate given / --ddmin-plan). Boot these\n"
              "# subset/complement DELTA matrices, apply your target predicate, then recurse.\n"
              "# Omitted NewWorld-default selectors remain ON; use explicit =0 for an off arm.\n"
              "# For the WIRED recursion instead, add e.g. --target-rung 4 (or\n"
              "# --target-terminal 68067ed4): fleet-boot auto-recurses to the minimal set.\n"
              "# See README-fleet-boot.md 'Guided search' for the full loop.",
              file=sys.stderr)
        return 0

    if opts.ddmin and has_predicate:
        pool_slots, slot_pool = setup_boot_runtime(opts)
        base_env = read_slot_base_env(opts.slot_boot)
        if not base_env:
            sys.exit("fleet-boot: cannot resolve ss-slot-boot base env via --print-resolved")
        full_gates = matrix["configs"][0]["env"].split()
        target = (f"rung>={opts.target_rung}" if opts.target_rung is not None else "") + \
                 (f" terminal~{opts.target_terminal}" if opts.target_terminal else "")
        if opts.target_signature:
            target = (target + f" sig~{opts.target_signature}").strip()
        print(f"fleet-boot ddmin: minimizing {len(full_gates)} gates toward target "
              f"[{target.strip()}], budget {opts.max_boots} boots, slots {pool_slots}, "
              f"timeout {opts.timeout}s (rounds run in parallel)", file=sys.stderr)

        # Reference-aware predicate: ddmin_recurse establishes the reference signature
        # from the full-gate boot and calls this factory with it (same-reason guard).
        predicate_factory = lambda ref_sig: make_predicate(opts, ref_sig)

        def boot_many(gate_lists):
            """Boot a round's candidate subsets CONCURRENTLY across the slot pool,
            order-aligned with the input (distinct-slot assignment via run_one's
            TOCTOU-safe explicit --slot path)."""
            cfgs = [{"label": f"ddmin-{len(g)}g-{i}", "env": " ".join(g)}
                    for i, g in enumerate(gate_lists)]
            results = [None] * len(cfgs)
            workers = max(1, len(pool_slots))
            with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
                futs = {ex.submit(run_one, c, opts, slot_pool): i
                        for i, c in enumerate(cfgs)}
                for fut in concurrent.futures.as_completed(futs):
                    results[futs[fut]] = fut.result()
            return results

        minimal, trace, used, note, ref_sig, converged = ddmin_recurse(
            full_gates, boot_many, predicate_factory, opts.max_boots, verbose=opts.verbose)
        dropped = [g for g in full_gates if g not in minimal]
        verdict = {
            "mode": "ddmin",
            "target": target.strip(),
            "reference_signature": ref_sig,
            "full_gates": full_gates,
            "minimal_gate_set": minimal,
            "minimal_env": " ".join(minimal),
            "dropped_gates": dropped,
            "boots_used": used,
            "converged": converged,
            "note": note,
            # CONSTRUCT-VALIDITY: the minimal set is a DELTA over the ss-slot-boot base
            # env, which ALWAYS boots the newworld/trampoline substrate. So a "dropped"
            # gate is not absent from the machine -- it is redundant *relative to that
            # base* for the reference signature. Report the base so the delta isn't
            # misread as "nothing else needed to boot".
            "base_env": base_env,
            "minimal_is_delta_over_base": True,
            "candidate_semantics": "delta-over-slot-and-machine-defaults",
            "reference_resolved_policy": trace[0].get("resolved_policy") if trace else None,
            "minimal_resolved_policy": next(
                (row.get("resolved_policy") for row in reversed(trace)
                 if row.get("gates") == minimal and row.get("config_verified")),
                None,
            ),
            "trace": trace,
        }
        label = ("minimal jointly-sufficient set" if converged
                 else "UNVERIFIED best-effort (budget-limited) set")
        print("\nFLEET-BOOT ddmin result:", file=sys.stderr)
        if ref_sig:
            print(f"  reference same-reason signature: terminal_kind="
                  f"{ref_sig.get('terminal_kind')} segv={ref_sig.get('segv')} "
                  f"(L{ref_sig.get('rung')})", file=sys.stderr)
        print(f"  {label} (DELTA over slot base) "
              f"({len(minimal)}/{len(full_gates)} gates, "
              f"{used} boots): {' '.join(minimal) or '(empty)'}", file=sys.stderr)
        print(f"  dropped (redundant vs base for this signature): "
              f"{' '.join(dropped) or '(none)'}", file=sys.stderr)
        if base_env:
            print(f"  slot base env (always present): {base_env}", file=sys.stderr)
        print(f"  note: {note}", file=sys.stderr)
        if opts.json:
            print(json.dumps(verdict, indent=2))
        if opts.json_out:
            with open(opts.json_out, "w") as f:
                json.dump(verdict, f, indent=2)
            print(f"fleet-boot: JSON verdict -> {opts.json_out}", file=sys.stderr)
        if opts.reap_when_done:
            reap = os.path.join(os.path.dirname(opts.slot_boot), "ss-reap.sh")
            if os.path.exists(reap):
                subprocess.run([reap], check=False)
        return 0

    pool_slots, slot_pool = setup_boot_runtime(opts)
    workers = len(pool_slots)
    cfgs = matrix["configs"]
    print(f"fleet-boot: {len(cfgs)} configs, {workers} concurrent worker(s) on "
          f"slots {pool_slots}, timeout {opts.timeout}s, "
          f"binary {opts.binary}", file=sys.stderr)
    slot_pool = SlotPool(pool_slots)

    results = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as ex:
        futs = {ex.submit(run_one, c, opts, slot_pool): c for c in cfgs}
        for fut in concurrent.futures.as_completed(futs):
            results.append(fut.result())

    ranked = print_table(results)
    verdict = to_json(ranked)

    if opts.json:
        print(json.dumps(verdict, indent=2))
    if opts.json_out:
        with open(opts.json_out, "w") as f:
            json.dump(verdict, f, indent=2)
        print(f"fleet-boot: JSON verdict -> {opts.json_out}", file=sys.stderr)

    if opts.reap_when_done:
        reap = os.path.join(os.path.dirname(opts.slot_boot), "ss-reap.sh")
        if os.path.exists(reap):
            subprocess.run([reap], check=False)

    if not any(r.get("ok") and r.get("config_verified") for r in results):
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
