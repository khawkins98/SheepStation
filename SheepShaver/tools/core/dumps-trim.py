#!/usr/bin/env python3
"""dumps-trim.py - dry-run-first trimmer for maintainer-local evidence dumps.

Why: the developer dumps root (sheeplib/dumps.py: $NS_DUMPS_DIR, else
[dirs] dumps in ~/.config/sheep/assets.toml, else ~/Library/Application
Support/SheepStation-dev/dumps; #3646) accumulates multi-GB RAM images, disk
images and captures until the host disk fills. Rule text: docs/planning/newsheep/
ASSETS-AND-TOOLING.md ("Evidence dump trim rule"). This tool only deletes
local files; nothing is uploaded.

Default is a DRY RUN. --apply hashes, writes dumps/TRIM-<date>.txt FIRST,
then deletes. Fails CLOSED: if `gh` or `git` cannot answer, every folder is
protected (an unknown reference is treated as a live reference).

What it does NOT establish: that a kept file is valuable, or that a
closed issue no longer needs its capture. It only enforces the age/state/
reference rule; the maintainer still decides whether to run --apply.
"""
import argparse, datetime, hashlib, json, os, re, subprocess, sys, time

BIG_EXT = {".dsk", ".img", ".iso", ".bin", ".ram", ".core", ".dmg", ".rom", ".raw", ".dump"}
BIG_NAME = re.compile(r"(ram|core|memdump|dump)[^/]*$", re.I)
MIN_SIZE = 50 * 1024 * 1024
FRESH_SECS = 24 * 3600
ISSUE_RE = re.compile(r"(?:^|[-_])(?:i|issue|pr)(\d{2,5})(?=[-_.]|$)")
README_RE = re.compile(r"(?:Refs?|Issue|#)\s*#?(\d{2,5})")


class CmdError(RuntimeError):
    def __init__(self, msg, rc):
        super().__init__(msg); self.rc = rc


def sh(cmd, cwd=None):
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=cwd, timeout=300)
    if r.returncode != 0:
        raise CmdError("%s failed: %s" % (cmd[:3], r.stderr.strip()[:200]), r.returncode)
    return r.stdout


def is_big_binary(path, size):
    if size < MIN_SIZE:
        return False
    ext = os.path.splitext(path)[1].lower()
    if ext in (".png", ".log", ".json", ".txt", ".md", ".tsv", ".csv", ".py", ".sh"):
        return False
    return ext in BIG_EXT or bool(BIG_NAME.search(os.path.basename(path))) or ext == ""


def linked_issues(folder_path, name):
    nums = {int(m) for m in ISSUE_RE.findall(name)}
    for rd in ("README.md", "README.txt", "README"):
        p = os.path.join(folder_path, rd) if os.path.isdir(folder_path) else None
        if p and os.path.isfile(p):
            try:
                with open(p, errors="replace") as f:
                    nums |= {int(m) for m in README_RE.findall(f.read(4096))}
            except OSError:
                pass
    return sorted(nums)


class Oracle:
    """Issue state and reference lookups; any failure sets .broken (fail closed)."""

    def __init__(self, repo, run=sh):
        self.repo, self.run, self.broken, self._state = repo, run, None, {}
        self.open_text = None

    def load_open(self):
        try:
            out = self.run(["gh", "issue", "list", "--state", "open", "--limit", "1000",
                            "--json", "number,body,comments"])
            parts = []
            for i in json.loads(out):
                parts.append(i.get("body") or "")
                parts += [c.get("body") or "" for c in i.get("comments") or []]
            self.open_text = "\n".join(parts)
        except Exception as e:  # fail closed
            self.broken = "gh open-issue listing: %s" % e

    def issue_closed(self, n):
        if n not in self._state:
            try:
                self._state[n] = json.loads(self.run(
                    ["gh", "issue", "view", str(n), "--json", "state"]))["state"].upper() == "CLOSED"
            except Exception:
                self._state[n] = None  # unknown -> protected
        return self._state[n]

    def in_docs(self, name):
        try:
            self.run(["git", "-C", self.repo, "grep", "-F", "-q", "-e", name, "origin/main", "--", "docs"])
            return True
        except CmdError as e:
            # git grep exits 1 with no stderr for "no match"; anything else is an error.
            return False if (e.rc == 1 and str(e).rstrip().endswith("failed:")) else None
        except Exception:
            return None  # real error -> protected


def running_argv(run=sh):
    try:
        return run(["ps", "-axo", "args="])
    except Exception:
        return None


def newest_mtime(root):
    best = 0
    for d, _, fs in os.walk(root):
        for f in fs:
            try:
                best = max(best, os.lstat(os.path.join(d, f)).st_mtime)
            except OSError:
                pass
    return best


def plan(dumps, oracle, now, min_days=7, max_days=30, argv=None):
    """Return (candidates, protected, errors). candidates: (folder, path, size, reason)."""
    cands, prot, errs = [], [], []
    if oracle.open_text is None:
        oracle.load_open()
    for name in sorted(os.listdir(dumps)):
        if name.startswith("TRIM-"):
            continue
        fp = os.path.join(dumps, name)
        if os.path.islink(fp):
            continue
        files = []
        if os.path.isdir(fp):
            for d, _, fs in os.walk(fp, onerror=lambda e: errs.append(str(e))):
                files += [os.path.join(d, f) for f in fs]
        else:
            files = [fp]
        big = []
        for p in files:
            try:
                st = os.lstat(p)
            except OSError as e:
                errs.append(str(e)); continue
            if is_big_binary(p, st.st_size) and now - st.st_mtime >= FRESH_SECS:
                big.append((p, st.st_blocks * 512))  # allocated, not apparent: images are often sparse
        if not big:
            continue
        why = None
        if oracle.broken:
            why = "gh unavailable (fail closed): " + oracle.broken
        elif argv is None:
            why = "ps unavailable (fail closed)"
        elif fp in argv:
            why = "path in a running process argv"
        elif name in oracle.open_text:
            why = "referenced by an open issue body/comment"
        else:
            r = oracle.in_docs(name)
            if r is None:
                why = "git grep of origin/main docs failed (fail closed)"
            elif r:
                why = "referenced by docs on origin/main"
        age = (now - newest_mtime(fp)) / 86400.0
        reason = None
        if not why:
            nums = linked_issues(fp, name)
            if age >= max_days:
                reason = "age %.0fd >= %dd" % (age, max_days)
            elif nums and age >= min_days:
                states = [oracle.issue_closed(n) for n in nums]
                if all(s is True for s in states):
                    reason = "age %.0fd >= %dd and issue(s) %s closed" % (age, min_days, nums)
                else:
                    why = "linked issue(s) %s open or unknown" % nums
            else:
                why = "too young (%.1fd) or no linked issue" % age
        if why:
            prot.append((name, sum(s for _, s in big), why))
        else:
            cands += [(name, p, s, reason) for p, s in big]
    return cands, prot, errs


def human(n):
    for u in ("B", "KB", "MB", "GB", "TB"):
        if n < 1024 or u == "TB":
            return "%.1f%s" % (n, u)
        n /= 1024.0


def sha_prefix(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 22), b""):
            h.update(chunk)
    return h.hexdigest()[:16]


def apply(dumps, cands, today, note):
    """Hash everything, write the manifest, only then delete. Returns (freed, failures)."""
    rows, failures = [], []
    for _, p, s, _ in cands:
        try:
            rows.append((s, sha_prefix(p), p))
        except OSError as e:
            failures.append("%s: %s" % (p, e))
    man = os.path.join(dumps, "TRIM-%s.txt" % today)
    with open(man, "a") as f:
        f.write("# TRIM-%s: %s\n" % (today, note))
        for s, h, p in rows:
            f.write("%d\t%s\t%s\n" % (s, h, p))
        f.flush(); os.fsync(f.fileno())
    freed = 0
    for s, _, p in rows:
        try:
            os.remove(p); freed += s
        except OSError as e:
            failures.append("%s: %s" % (p, e))
    if failures:
        with open(man, "a") as f:
            f.writelines("# NOT-DELETED %s\n" % x for x in failures)
    return freed, failures


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    # Resolved, never created: a trim of a folder that does not exist plans nothing.
    _tools = os.path.dirname(os.path.dirname(os.path.realpath(__file__)))
    if _tools not in sys.path:
        sys.path.insert(0, _tools)
    from sheeplib.dumps import dumps_root
    ap.add_argument("--dumps", default=None,
                    help="dumps root (default: the resolved root, see sheeplib/dumps.py)")
    ap.add_argument("--apply", action="store_true", help="delete (default is dry run)")
    ap.add_argument("--min-days", type=int, default=7)
    ap.add_argument("--max-days", type=int, default=30)
    ap.add_argument("--repo", default=os.path.abspath(os.path.join(os.path.dirname(os.path.realpath(__file__)), "..", "..", "..")))
    ap.add_argument("--note", default="removed large binaries per ASSETS-AND-TOOLING trim rule")
    a = ap.parse_args(argv)
    if a.dumps is None:
        a.dumps = str(dumps_root())
    print("dumps root: %s" % a.dumps)
    if not os.path.isdir(a.dumps):
        # Fail loud, not "nothing to trim": a wrong or unset root would otherwise read as a
        # clean, empty trim (#3646 review). Exit 2 = not measured.
        print("dumps-trim: no dumps folder at %s; set NS_DUMPS_DIR or [dirs] dumps in "
              "~/.config/sheep/assets.toml, or pass --dumps" % a.dumps, file=sys.stderr)
        return 2
    subprocess.run(["git", "-C", a.repo, "fetch", "-q", "origin", "main"], capture_output=True)
    cands, prot, errs = plan(a.dumps, Oracle(a.repo), time.time(), a.min_days, a.max_days, running_argv())
    per = {}
    for n, _, s, r in cands:
        per.setdefault(n, [0, r])[0] += s
    total = sum(s for _, _, s, _ in cands)
    print("%s: %d files in %d folders" % ("APPLY" if a.apply else "DRY RUN", len(cands), len(per)))
    for n, (s, r) in sorted(per.items(), key=lambda kv: -kv[1][0])[:25]:
        print("  %10s  %s  [%s]" % (human(s), n, r))
    print("Reclaimable: %s" % human(total))
    pt = sum(s for _, s, _ in prot)
    print("Protected/kept large binaries: %s in %d folders" % (human(pt), len(prot)))
    for n, s, w in sorted(prot, key=lambda x: -x[1])[:10]:
        print("  %10s  %s  (%s)" % (human(s), n, w))
    for e in errs:
        print("unreadable (reported, not fatal): " + e, file=sys.stderr)
    if a.apply and cands:
        freed, fails = apply(a.dumps, cands, datetime.date.today().strftime("%Y%m%d"), a.note)
        print("Freed %s; %d failures" % (human(freed), len(fails)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
