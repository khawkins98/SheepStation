#!/usr/bin/env python3
"""Atomic, local provenance receipts for tools/gates.sh (#1463)."""
import argparse, datetime, hashlib, json, os, pathlib, subprocess, sys, tempfile

SCHEMA = 1
def now(): return datetime.datetime.now(datetime.timezone.utc).isoformat().replace("+00:00", "Z")
def atom(path, value):
    path = pathlib.Path(path); path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=".receipt-", dir=path.parent)
    with os.fdopen(fd, "w") as f: json.dump(value, f, sort_keys=True, indent=2); f.write("\n")
    os.replace(tmp, path)
def git(root, args):
    try:
        return {"status":"MEASURED", "value":subprocess.check_output(
            ["git", "-C", root, *args], text=True, stderr=subprocess.PIPE, timeout=60).strip()}
    except (OSError, subprocess.CalledProcessError, subprocess.TimeoutExpired) as e:
        return {"status":"UNMEASURED", "error":str(e)}

def git_bytes(root, args):
    try:
        value = subprocess.check_output(["git", "-C", root, *args], stderr=subprocess.PIPE, timeout=60)
        return {"status":"MEASURED", "sha256":hashlib.sha256(value).hexdigest(),
                "bytes":len(value)}
    except (OSError, subprocess.CalledProcessError, subprocess.TimeoutExpired) as e:
        return {"status":"UNMEASURED", "error":str(e)}

def source(root):
    # Git's binary full-index diff binds staged/unstaged tracked content and
    # modes, not merely dirty path names. Disable configurable presentation
    # helpers so the endpoint observation cannot invoke or trust an external
    # diff driver. The commands are separate snapshots, not an atomic seal.
    return {"head":git(root,["rev-parse","HEAD"]),
            "tree":git(root,["rev-parse","HEAD^{tree}"]),
            "index":git_bytes(root,["ls-files","--stage","-z"]),
            "dirty":git(root,["status","--porcelain=v1","--untracked-files=no"]),
            "tracked_delta":git_bytes(root,["diff","--no-ext-diff","--no-textconv",
                                             "--binary","--full-index","HEAD","--", "."]),
            "scope":"non-atomic tracked Git endpoint state using Git's content representation; untracked/ignored files, configure state, toolchain, raw pre-filter working bytes and change-and-restore between endpoints are excluded"}

def source_measured(value):
    return all(value[name].get("status") == "MEASURED"
               for name in ("head","tree","index","dirty","tracked_delta"))

def source_equal(first, last):
    return source_measured(first) and source_measured(last) and all(
        first[name] == last[name]
        for name in ("head","tree","index","dirty","tracked_delta"))
def load(path): return json.loads(pathlib.Path(path).read_text())
def build_identity(p):
    # #1957: `sha256` stays the whole-file hash it always was.  `build_identity` is an
    # ADDED field: a hash of what dyld loads, excluding the checkout-path-dependent debug
    # map, so two builds of one source in different directories can be matched.  Scheme
    # and limits: SheepShaver/tools/sheeplib/build_identity.py.  A missing module (e.g. a
    # copied-out receipt helper) is UNMEASURED, never a silent omission.
    try:
        sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent.parent / "SheepShaver" / "tools"))
        from sheeplib import build_identity as bi
    except ImportError as e:
        return {"status":"UNMEASURED", "reason":f"build_identity module unavailable: {e}"}
    finally:
        sys.path.pop(0)
    return bi.measure(p)
def binary(path):
    p=pathlib.Path(path)
    if not p.is_file(): return {"status":"UNMEASURED", "reason":"binary missing", "path":str(p)}
    return {"status":"MEASURED", "path":str(p.resolve()), "sha256":hashlib.sha256(p.read_bytes()).hexdigest(), "build_identity":build_identity(p), "observation":"file only; not loaded-image attestation"}
def artifact(d, name, started):
    if started: return {"status":"PENDING", "reason":"gate has not completed"}
    if name == "build-ss" or name.startswith("test-jit"):
        prefix = "after-build:" + name if name == "build-ss" else "after:" + name
        for obs in reversed(d["binary_observations"]):
            if obs["stage"] == prefix: return {"status":obs["status"], "observation_stage":obs["stage"], "reason":obs.get("reason", "emulator file observation")}
        return {"status":"UNMEASURED", "reason":"expected emulator file observation was unavailable"}
    if name in ("machine suite", "portable machine suite (CI check-portable)", "e2e-test (offline)"):
        return {"status":"UNMEASURED", "reason":"suite executables were not enumerated by this receipt"}
    return {"status":"N/A", "reason":"no built artifact is in this receipt's scope"}
def main():
    ap=argparse.ArgumentParser(); sub=ap.add_subparsers(dest="op",required=True)
    for n in ("start","finish"):
        p=sub.add_parser(n); p.add_argument("receipt"); p.add_argument("--tier"); p.add_argument("--reason",default=""); p.add_argument("--exit",type=int); p.add_argument("--status"); p.add_argument("--root")
    p=sub.add_parser("gate"); p.add_argument("receipt"); p.add_argument("--name",required=True); p.add_argument("--extractor",required=True); p.add_argument("--start",required=True); p.add_argument("--end",required=True); p.add_argument("--exit",required=True,type=int); p.add_argument("--status",required=True); p.add_argument("--log",required=True); p.add_argument("--kind",required=True); p.add_argument("command",nargs="*")
    p=sub.add_parser("gate-start"); p.add_argument("receipt"); p.add_argument("--name",required=True); p.add_argument("--extractor",required=True); p.add_argument("--start",required=True); p.add_argument("--log",required=True); p.add_argument("--kind",required=True); p.add_argument("command",nargs="*")
    p=sub.add_parser("binary"); p.add_argument("receipt"); p.add_argument("--stage",required=True); p.add_argument("path")
    a=ap.parse_args(); root=os.path.realpath(os.getcwd())
    if a.op == "start":
        root=os.path.realpath(a.root or root)
        atom(a.receipt,{"schema_version":SCHEMA,"complete":False,"started_utc":now(),"tier":a.tier,"reason":a.reason,"checkout":root,"source":source(root),"gates":[],"binary_observations":[]}); return
    d=load(a.receipt)
    if a.op == "finish":
        status = a.status or ("PASS" if a.exit==0 else "FAIL")
        if status == "INTERRUPTED":
            for gate in d["gates"]:
                if gate.get("status") == "RUNNING":
                    gate["status"] = "UNMEASURED"
                    gate["outcome"] = "child outcome unavailable after runner interruption"
                    gate["artifact"] = {"status":"UNMEASURED", "reason":"gate interrupted before artifact disposition"}
        finish_source = source(d["checkout"])
        endpoint_equal = source_equal(d["source"], finish_source)
        requested_status, requested_exit = status, a.exit
        if status == "PASS" and not endpoint_equal:
            status, a.exit = "UNMEASURED", 2
        d.update({"complete":status != "INTERRUPTED", "finished_utc":now(),
                  "exit_status":a.exit, "status":status,
                  "gate_status":requested_status, "gate_exit_status":requested_exit,
                  "source_finish":finish_source,
                  "source_endpoint_equal":endpoint_equal,
                  "source_measured":source_measured(d["source"]) and source_measured(finish_source),
                  "source_valid":endpoint_equal,
                  "source_verdict_reason":("tracked Git endpoint identities match"
                                           if endpoint_equal else
                                           "tracked Git endpoint identity unavailable or changed")})
    elif a.op in ("gate", "gate-start"):
        entry={"name":a.name,"extractor":a.extractor,"cwd":root,"start_utc":a.start,"log":a.log,"command":{"kind":a.kind,"argv":a.command if a.kind=="external-argv" else None,"function":a.command[0] if a.kind=="shell-function" and a.command else None}}
        if a.op == "gate-start": entry["status"]="RUNNING"; entry["artifact"]=artifact(d,a.name,True); d["gates"].append(entry)
        else:
            entry.update({"end_utc":a.end,"exit_status":a.exit,"status":a.status,"artifact":artifact(d,a.name,False)})
            for i, old in enumerate(d["gates"]):
                if old["name"] == a.name and old.get("status") == "RUNNING": d["gates"][i]=entry; break
            else: d["gates"].append(entry)
    else: d["binary_observations"].append({"stage":a.stage,"at_utc":now(),**binary(a.path)})
    atom(a.receipt,d)
    if a.op == "finish" and d["status"] == "UNMEASURED":
        raise SystemExit(2)
if __name__ == "__main__": main()
