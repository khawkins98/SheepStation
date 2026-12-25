#!/usr/bin/env python3
"""public_cutover.py -- build the public repository locally, reproducibly (#3646).

WHY (technical).  The public repo is the real upstream lineage plus one squashed import
commit of the curated tree that tools/public_export.py produces.  The 2026-12-03 manual
rehearsal found three traps a hand-run cutover falls into:
  1. `git add -A` after copying the export silently dropped 45 force-tracked files that
     .gitignore matches (dyngen_precompiled/*.hpp, Info.plists, *.log fixtures, tests).
  2. Fetching from the private repo into the cutover repo auto-followed 33 rewritten
     private tags and pulled in the rewritten (#491) lineage objects.
  3. docs/dev/HANDOFF.md's RIGHT-NOW-VERIFIED-AT marker names a private commit, so the
     docs gate (check_handoff_freshness.py) fails on a fresh public clone.
This tool scripts every step and asserts the outcome of each, so a cutover cannot
quietly repeat them.

WHY (plain).  The public repository gets one shot at a clean first push.  A script that
checks its own result is safer than a checklist someone follows at midnight.

WHAT IT DOES
  1. `git init` a new repo in --out; fetch [cutover].lineage_base BY SHA (no tags) from
     [cutover].lineage_url; check it out as `main`; verify its tree.
  2. Cherry-pick each [[cutover.cherry_pick]] (fetched by SHA); fail if it does not apply
     cleanly or its result tree differs from the pinned one.
  3. Run `public_export.py --check --strict` for the private source SHA into a temp dir.
     The exporter refuses a SHA that is not on an origin/ branch; so does this tool, first.
  4. Replace the working tree with the export, `git add -A -f`, and commit ONE import
     commit.  Then compare every committed path, mode and blob ID with the export
     (exactly; nothing is edited first): any file lost to .gitignore or changed by
     .gitattributes fails.
  5. Assert there are no tags, no remotes, no ref other than refs/heads/main, that main is
     exactly base + cherry-picks + import + stamp, and that the private source commit
     object is absent.  The private repo is never a fetch source: URLs that point at it are
     refused, and only https:// URLs are accepted (file:// with --allow-local-upstream, for
     the unit tests).
  6. HANDOFF stamp commit (choice and reasons): the exporter cannot know any public SHA and
     the import commit cannot name itself, so a small follow-up commit stamps
     RIGHT-NOW-VERIFIED-AT with the import commit's SHA and adds the banner line
     "RIGHT NOW reflects the private development state at <source>, imported in <import>".
     Prose copies of the old private stamp stay, because they are true; they are declared
     in a RIGHT-NOW-IMPORTED-FROM marker, which check_handoff_freshness.py accepts only in
     prose and only for commits this repository does not have.  The `git log` drift
     command is re-pointed at the import.  Stamping the lineage tip instead (an earlier
     revision) was rejected in review: that commit has no HANDOFF at all.
  Every commit this tool makes uses one date: --date, or by default the private source
  commit's committer date, so the same inputs always give the same SHAs.
  7. Fetch each [[cutover.merge_base]] witness into a temporary ref, require a merge-base,
     delete the ref and gc; check docs/archive, the forbidden stub banner and .claude/ are
     absent; run the manifest's [checks].commands and check_handoff_freshness.py inside
     the built repo; print a summary and the manual push commands WITHOUT running them.

WHAT IT DOES NOT DO.  It never pushes, never creates a GitHub repository, never fetches
from the private repo, and never reads global or system git config (the rehearsal found
a work email there): the identity comes only from --author-name/--author-email.  Builds
and test tiers are not run; their absence is UNMEASURED.  Content scanning (ROM listings)
is the exporter's and the reviewer's job, not this tool's.

Usage:
    public_cutover.py --out DIR --author-name NAME --author-email EMAIL
                      [--rev origin/main] [--repo .] [--manifest FILE] [--remote origin]
                      [--date ISO8601] [--public-url URL] [--keep-export] [--dry-run]
Exit 0 on success, 1 on a failed verification, 2 on a usage or setup error.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import tomllib
from dataclasses import dataclass, field
from pathlib import Path

HERE = Path(__file__).resolve().parent
EXPORTER = HERE / "public_export.py"
HANDOFF = "docs/dev/HANDOFF.md"
FRESHNESS = "tools/check_handoff_freshness.py"
TOOL_VERSION = "1"
FULL_SHA = re.compile(r"[0-9a-f]{40}\Z")
# Same patterns as check_handoff_freshness.py; duplicated (not imported) because the
# checker in the EXPORTED tree is what finally judges the result.
MARKER = re.compile(r"<!--\s*RIGHT-NOW-VERIFIED-AT:\s*([0-9a-f]{7,40})\s*-->")
BANNER_SHA = re.compile(r"\b(?=[0-9a-f]*\d)[0-9a-f]{7,40}\b")
HEADING = re.compile(r"^## ", re.M)
# The rules of .githooks/commit-msg, which does not exist in the new repo until after the
# import, plus generic generated-by footers (#491: these cost a history rewrite once).
FORBIDDEN_TRAILERS = re.compile(
    r"^[ \t]*(co-authored-by|claude-session)[ \t]*:|claude\.ai/code|generated (with|by) \[?",
    re.I | re.M)

_spec = importlib.util.spec_from_file_location("public_export", EXPORTER)
pe = importlib.util.module_from_spec(_spec)
# Python 3.12 dataclasses resolve postponed annotations through sys.modules.
sys.modules[_spec.name] = pe
_spec.loader.exec_module(pe)


class CutoverError(Exception):
    """A setup problem (exit 2)."""


class VerifyError(Exception):
    """A verification of the built repository failed (exit 1)."""


# ----------------------------------------------------------------- config

@dataclass
class Pick:
    url: str
    commit: str
    result_tree: str | None


@dataclass
class Witness:
    name: str
    url: str
    ref: str


@dataclass
class Config:
    project: str
    source_repo: str
    lineage_until: str
    lineage_url: str
    lineage_base: str
    lineage_base_tree: str
    picks: list[Pick] = field(default_factory=list)
    witnesses: list[Witness] = field(default_factory=list)
    check_commands: list[list[str]] = field(default_factory=list)
    forbidden_text: list[str] = field(default_factory=list)


def _sha(value, what: str) -> str:
    if not isinstance(value, str) or not FULL_SHA.match(value):
        raise CutoverError(f"[cutover] {what} must be a full 40-hex SHA, got {value!r}")
    return value


def _url(value, what: str, allow_local: bool) -> str:
    # Only https:// upstreams.  ssh/git URLs are refused because the private repo is normally
    # reached over ssh with the maintainer's key; file:// and bare paths are refused because a
    # local clone could be (or contain) the private repo.  --allow-local-upstream admits
    # file:// for the unit-test fixtures only; a bare path is never accepted.
    ok = r"(https|file)://" if allow_local else r"https://"
    if not isinstance(value, str) or not re.match(ok, value):
        hint = " or file:// URL" if allow_local else " URL (file:// needs --allow-local-upstream)"
        raise CutoverError(f"[cutover] {what} must be an https://{hint}, got {value!r}")
    return value


def parse_config(text: str, allow_local: bool = False) -> Config:
    try:
        data = tomllib.loads(text)
    except tomllib.TOMLDecodeError as e:
        raise CutoverError(f"manifest is not valid TOML: {e}") from e
    m = pe.parse_manifest(text)
    c = data.get("cutover")
    if not c:
        raise CutoverError("manifest has no [cutover] table")
    for key in ("project", "source_repo", "lineage_until"):
        if not isinstance(c.get(key), str) or not c[key]:
            raise CutoverError(f"[cutover].{key} must be a non-empty string")
    picks = [Pick(_url(p.get("url"), "cherry_pick.url", allow_local), _sha(p.get("commit"), "cherry_pick.commit"),
                  _sha(p["result_tree"], "cherry_pick.result_tree") if "result_tree" in p else None)
             for p in c.get("cherry_pick", [])]
    witnesses = []
    for w in c.get("merge_base", []):
        if not w.get("name") or not w.get("ref"):
            raise CutoverError("[[cutover.merge_base]] needs name, url and ref")
        witnesses.append(Witness(str(w["name"]), _url(w.get("url"), "merge_base.url", allow_local), str(w["ref"])))
    return Config(c["project"], c["source_repo"], c["lineage_until"],
                  _url(c.get("lineage_url"), "lineage_url", allow_local),
                  _sha(c.get("lineage_base"), "lineage_base"),
                  _sha(c.get("lineage_base_tree"), "lineage_base_tree"),
                  picks, witnesses, m.check_commands, m.forbidden_text)


def norm_url(url: str) -> str:
    """Comparable form of a git URL: host/owner/repo, lowercase, no scheme/user/.git."""
    u = url.strip().lower()
    u = re.sub(r"^[a-z+]+://", "", u)
    u = re.sub(r"^[^@/]+@", "", u)          # user@ of scp-style and ssh:// URLs
    u = u.replace(":", "/", 1) if "/" not in u.split(":", 1)[0] and ":" in u else u
    return re.sub(r"(\.git)?/*$", "", u)


def refuse_private_urls(cfg: Config, private_urls: list[str]) -> None:
    """Trap 2: the private repo must never be a fetch source in the cutover repo."""
    private = {norm_url(u) for u in private_urls if u}
    private.add(f"github.com/{cfg.source_repo.lower()}")
    urls = [cfg.lineage_url] + [p.url for p in cfg.picks] + [w.url for w in cfg.witnesses]
    for url in urls:
        n = norm_url(url)
        if n in private or n.endswith("/" + cfg.source_repo.lower()):
            raise CutoverError(f"refusing to fetch {url}: it is the private source repository")


# ----------------------------------------------------------------- git helpers

def isolated_env(name: str, email: str, date: str | None) -> dict:
    """Environment for every git call in the output repo.

    No global/system config (a work email lives there), no inherited GIT_* variables, and
    the identity only from the command line, for author AND committer.
    """
    env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    env.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1",
               GIT_AUTHOR_NAME=name, GIT_AUTHOR_EMAIL=email,
               GIT_COMMITTER_NAME=name, GIT_COMMITTER_EMAIL=email,
               GIT_TERMINAL_PROMPT="0")
    if date:
        env.update(GIT_AUTHOR_DATE=date, GIT_COMMITTER_DATE=date)
    return env


class Repo:
    # Hooks off (a global hooksPath could inject trailers), no signing prompts, no
    # line-ending conversion, symlinks as symlinks.
    CONFIG = ["-c", "core.hooksPath=" + os.devnull, "-c", "commit.gpgsign=false",
              "-c", "core.autocrlf=false", "-c", "core.symlinks=true",
              "-c", "init.defaultBranch=main", "-c", "advice.detachedHead=false"]

    def __init__(self, path: Path, env: dict):
        self.path, self.env = path, env

    def run(self, *args: str, check: bool = True, timeout: int = 3600) -> subprocess.CompletedProcess:
        proc = subprocess.run(["git", *self.CONFIG, "-C", str(self.path), *args], env=self.env,
                              capture_output=True, text=True, timeout=timeout)
        if check and proc.returncode != 0:
            raise CutoverError(f"git {' '.join(args)} failed: {proc.stderr.strip()}")
        return proc

    def out(self, *args: str) -> str:
        return self.run(*args).stdout.strip()

    def fetch(self, url: str, src: str, dest: str) -> None:
        """Fetch one object or ref by URL into a temporary ref: no remote, no tags, no FETCH_HEAD."""
        self.run("fetch", "--quiet", "--no-tags", "--no-write-fetch-head", url, f"+{src}:{dest}")


def log(msg: str) -> None:
    print(f"public-cutover: {msg}", flush=True)


# ----------------------------------------------------------------- HANDOFF re-stamp

def stamp_handoff(text: str, import_sha: str, source_sha: str) -> tuple[str, str | None]:
    """Stamp RIGHT NOW at the public import commit, keeping the banner true.

    Run for the follow-up STAMP commit, whose parent is the import, so the marker names a
    commit that contains this HANDOFF.  Within the banner (marker to first `## `, the
    checker's rule) copies of the old private stamp on `git log` lines become `import_sha`
    (that is the drift command a reader runs); copies in prose stay, because they truthfully
    name the private commit RIGHT NOW was verified against.  A RIGHT-NOW-IMPORTED-FROM marker
    declares those foreign SHAs (and the private source) to check_handoff_freshness.py,
    which accepts them only in prose and only if this repository does not have them.
    Returns (new_text, old_sha); old_sha is None (text unchanged) when there is no marker.
    """
    m = MARKER.search(text)
    if not m:
        return text, None
    old = m.group(1)
    stop = HEADING.search(text, m.end())
    end = stop.start() if stop else len(text)

    def same(t: re.Match) -> str:
        tok = t.group(0)
        return import_sha if (old.startswith(tok) or tok.startswith(old)) else tok

    banner = "".join(BANNER_SHA.sub(same, line) if "git log" in line else line
                     for line in text[m.end():end].splitlines(keepends=True))
    provenance = " ".join(dict.fromkeys([source_sha, old]))
    header = (f"<!-- RIGHT-NOW-VERIFIED-AT: {import_sha} -->\n"
              f"<!-- RIGHT-NOW-IMPORTED-FROM: {provenance} -->\n\n"
              f"> **Public import.** RIGHT NOW reflects the private development state at\n"
              f"> `{source_sha}`, imported in `{import_sha}`.\n"
              f"> Commit IDs below that this history lacks name the private archive.\n")
    return text[:m.start()] + header + "\n" + banner.lstrip("\n") + text[end:], old


# ----------------------------------------------------------------- tree comparison

def blob_oid(data: bytes) -> str:
    return hashlib.sha1(b"blob %d\0" % len(data) + data).hexdigest()


def expected_tree(root: Path, overrides: dict[str, bytes] | None = None) -> dict[str, tuple[str, str]]:
    """{path: (mode, blob id)} for every file under `root` (no .git), as git would store it."""
    overrides = overrides or {}
    want = {}
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if not (Path(dirpath) == root and d == ".git")]
        for d in list(dirnames):           # os.walk lists symlinks to dirs as dirs
            if (Path(dirpath) / d).is_symlink():
                filenames.append(d)
                dirnames.remove(d)
        for name in filenames:
            p = Path(dirpath) / name
            rel = p.relative_to(root).as_posix()
            if p.is_symlink():
                want[rel] = ("120000", blob_oid(os.readlink(p).encode()))
            else:
                data = overrides.get(rel, p.read_bytes())
                want[rel] = ("100755" if os.access(p, os.X_OK) else "100644", blob_oid(data))
    return want


def committed_tree(repo: Repo, rev: str = "HEAD") -> dict[str, tuple[str, str]]:
    raw = repo.run("ls-tree", "-r", "-z", "--full-tree", rev).stdout
    have = {}
    for rec in raw.split("\0"):
        if rec:
            meta, path = rec.split("\t", 1)
            mode, _kind, oid = meta.split()
            have[path] = (mode, oid)
    return have


def compare_trees(want: dict, have: dict) -> list[str]:
    problems = []
    for p in sorted(set(want) - set(have)):
        problems.append(f"missing from commit (ignored or dropped?): {p}")
    for p in sorted(set(have) - set(want)):
        problems.append(f"in commit but not in export: {p}")
    for p in sorted(set(want) & set(have)):
        if want[p][0] != have[p][0]:
            problems.append(f"mode {have[p][0]} != export {want[p][0]}: {p}")
        elif want[p][1] != have[p][1]:
            problems.append(f"content differs from export (attributes/filters?): {p}")
    return problems


def check_message(msg: str, ascii_only: bool = False) -> None:
    if ascii_only and not msg.isascii():
        raise VerifyError("commit message is not plain ASCII (CONTRIBUTING.md)")
    hit = FORBIDDEN_TRAILERS.search(msg)
    if hit:
        raise VerifyError(f"commit message carries a forbidden attribution: {hit.group(0)!r}")


def check_identity(name: str, email: str) -> None:
    if not name.strip() or "\n" in name or "<" in name or ">" in name:
        raise CutoverError("--author-name must be a single plain line")
    if not re.fullmatch(r"[^\s<>@]+@[^\s<>@]+", email):
        raise CutoverError("--author-email must look like user@host")
    if re.search(r"claude|anthropic", name + " " + email, re.I):
        raise CutoverError("the import author must be the maintainer, not an assistant")


# ----------------------------------------------------------------- steps

def repo_name(url: str) -> str:
    """owner/repo for a GitHub URL, else the URL itself (test fixtures)."""
    n = norm_url(url)
    return n.removeprefix("github.com/") if n.startswith("github.com/") else url


def import_message(cfg: Config, src_sha: str, export_report: dict, base: str, tip: str,
                   picks: list[Pick]) -> str:
    lines = [
        f"Import {cfg.project} from the private development archive",
        "",
        "Squashed import of the curated public tree exported by",
        f"tools/public_export.py (tool version {export_report.get('tool_version')}) from the",
        f"private development repository {cfg.source_repo} at commit",
        f"{src_sha}.",
        "",
        f"History before {cfg.lineage_until} is upstream SheepShaver/macemu lineage:",
        f"  {repo_name(cfg.lineage_url)} {base}",
    ]
    lines += [f"  cherry-pick of {repo_name(p.url)} {p.commit}" for p in picks]
    lines += [
        f"The private repository's own history from {cfg.lineage_until} onward is",
        "squashed into this one commit; the private repository is kept as",
        "the archive.",
    ]
    return "\n".join(lines) + "\n"


def stamp_message(old: str, import_sha: str, source_sha: str) -> str:
    return (f"Stamp HANDOFF RIGHT NOW at the public import\n\n"
            f"{HANDOFF} named private commit\n{old}\n"
            f"as its RIGHT-NOW-VERIFIED-AT stamp; this repository does not have it.\n"
            f"The stamp now names the import commit\n{import_sha},\n"
            f"and the banner says RIGHT NOW reflects private source commit\n"
            f"{source_sha}.\n")


def run_export(source_repo: Path, src_sha: str, dest: Path, manifest: Path | None,
               remote: str) -> dict:
    report = dest.parent / "export.report.md"
    argv = [sys.executable, str(EXPORTER), "--repo", str(source_repo), "--rev", src_sha,
            "--out", str(dest), "--report", str(report), "--remote", remote, "--check", "--strict"]
    if manifest:
        argv += ["--manifest", str(manifest)]
    env = {k: v for k, v in os.environ.items() if not k.startswith("GIT_")}
    proc = subprocess.run(argv, capture_output=True, text=True, env=env, timeout=7200)
    for line in (proc.stdout + proc.stderr).strip().splitlines():
        log(f"  export| {line}")
    if proc.returncode != 0:
        raise VerifyError(f"public_export.py --check --strict exited {proc.returncode}")
    return json.loads(report.with_suffix(".json").read_text())


def run_checker(repo: Repo, cmd: list[str]) -> dict:
    argv = [sys.executable if cmd[0] in ("python3", "python") else cmd[0], *cmd[1:]]
    env = {k: v for k, v in repo.env.items() if not k.startswith("GIT_AUTHOR")
           and not k.startswith("GIT_COMMITTER")}
    # Keep Python checkers from leaving ignored __pycache__/*.pyc files in the built repo.
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    proc = subprocess.run(argv, cwd=repo.path, env=env, capture_output=True, text=True, timeout=1800)
    tail = (proc.stdout + proc.stderr).strip().splitlines()
    return {"command": " ".join(cmd), "returncode": proc.returncode, "tail": tail[-6:]}


def assert_isolated(repo: Repo, base: str, n_top: int, src_sha: str) -> list[str]:
    """Trap 2: nothing from the private repo, and nothing but main, in the output repo."""
    problems = []
    tags = repo.out("tag", "--list")
    if tags:
        problems.append(f"tags present: {tags.split()[:5]}")
    remotes = repo.out("remote")
    if remotes:
        problems.append(f"remotes present: {remotes.split()}")
    refs = repo.out("for-each-ref", "--format=%(refname)").split()
    if refs != ["refs/heads/main"]:
        problems.append(f"refs other than refs/heads/main: {refs}")
    count = repo.run("rev-list", "--count", f"{base}..main", check=False).stdout.strip()
    if count != str(n_top):
        problems.append(f"main is not base + cherry-pick(s) + import [+ stamp]: {count} commits "
                        f"above base, expected {n_top}")
    if repo.run("merge-base", "--is-ancestor", base, "main", check=False).returncode != 0:
        problems.append("lineage base is not an ancestor of main")
    if repo.run("cat-file", "-e", f"{src_sha}^{{commit}}", check=False).returncode == 0:
        problems.append(f"private source commit {src_sha} is present in the output repo")
    for f in ("FETCH_HEAD", "ORIG_HEAD", "CHERRY_PICK_HEAD"):
        if (repo.path / ".git" / f).exists():
            problems.append(f".git/{f} left behind")
    return problems


def gc(repo: Repo) -> None:
    for f in ("FETCH_HEAD", "ORIG_HEAD"):
        (repo.path / ".git" / f).unlink(missing_ok=True)
    repo.run("reflog", "expire", "--expire=now", "--all")
    repo.run("gc", "--quiet", "--prune=now")


def cutover(args, cfg: Config, src_sha: str, manifest: Path | None) -> dict:
    out: Path = args.out
    env = isolated_env(args.author_name, args.author_email, args.date)
    out.mkdir(parents=True, exist_ok=True)
    repo = Repo(out, env)
    summary: dict = {"source_sha": src_sha, "out": str(out), "tool_version": TOOL_VERSION,
                     "date": args.date}

    # 1. Lineage base, by SHA, no tags.
    repo.run("init", "--quiet")
    log(f"step 1: fetch lineage base {cfg.lineage_base} from {cfg.lineage_url}")
    repo.fetch(cfg.lineage_url, cfg.lineage_base, "refs/cutover/base")
    tree = repo.out("rev-parse", f"{cfg.lineage_base}^{{tree}}")
    if tree != cfg.lineage_base_tree:
        raise VerifyError(f"lineage base tree {tree} != configured {cfg.lineage_base_tree}")
    repo.run("checkout", "--quiet", "-B", "main", cfg.lineage_base)
    repo.run("update-ref", "-d", "refs/cutover/base")
    summary["lineage_base"] = cfg.lineage_base

    # 2. Cherry-picks.
    for p in cfg.picks:
        log(f"step 2: cherry-pick {p.commit} from {p.url}")
        repo.fetch(p.url, p.commit, "refs/cutover/pick")
        proc = repo.run("cherry-pick", "-x", p.commit, check=False)
        repo.run("update-ref", "-d", "refs/cutover/pick")
        if proc.returncode != 0:
            repo.run("cherry-pick", "--abort", check=False)
            raise VerifyError(f"cherry-pick {p.commit} did not apply cleanly: {proc.stderr.strip()}")
        got = repo.out("rev-parse", "HEAD^{tree}")
        if p.result_tree and got != p.result_tree:
            raise VerifyError(f"cherry-pick {p.commit} gave tree {got}, expected {p.result_tree}")
    tip = repo.out("rev-parse", "HEAD")
    summary["lineage_tip"] = tip

    # 3. Export.
    tmp = Path(tempfile.mkdtemp(prefix="public-cutover-"))
    try:
        export_dir = tmp / "export"
        log(f"step 3: public_export.py --check --strict at {src_sha}")
        report = run_export(args.repo, src_sha, export_dir, manifest, args.remote)
        for suffix in (".md", ".json"):
            shutil.copy2(tmp / f"export.report{suffix}", out.with_name(out.name + f".export-report{suffix}"))
        summary["export"] = {k: report.get(k) for k in (
            "tool_version", "tool_sha256", "manifest_sha256", "source_files", "exported_files",
            "excluded_files", "links_rewritten")}
        summary["export"]["checks"] = [(c["command"], c["returncode"]) for c in report.get("checks") or []]

        # 4. Replace the working tree, re-stamp HANDOFF, import.
        log("step 4: replace working tree with the export and commit the import")
        for child in out.iterdir():
            if child.name == ".git":
                continue
            if child.is_dir() and not child.is_symlink():
                shutil.rmtree(child)
            else:
                child.unlink()
        shutil.copytree(export_dir, out, symlinks=True, dirs_exist_ok=True)
        msg = import_message(cfg, src_sha, report, cfg.lineage_base, tip, cfg.picks)
        check_message(msg, ascii_only=True)
        msg_file = tmp / "import-msg.txt"
        msg_file.write_text(msg)
        repo.run("add", "-A", "-f", ".")
        repo.run("commit", "--quiet", "--no-verify", "-F", str(msg_file))
        want = expected_tree(export_dir)
        have = committed_tree(repo)
        problems = compare_trees(want, have)
        if problems:
            raise VerifyError(f"import commit does not match the export ({len(problems)} problems):\n  "
                              + "\n  ".join(problems[:40]))
        summary["files"] = {"export": len(want), "committed": len(have),
                            "executable": sum(1 for m, _ in have.values() if m == "100755"),
                            "symlinks": sum(1 for m, _ in have.values() if m == "120000"),
                            "export_report_files": report.get("exported_files")}
        if report.get("exported_files") not in (None, len(want)):
            raise VerifyError(f"export report says {report.get('exported_files')} files, tree has {len(want)}")
    finally:
        if args.keep_export:
            log(f"export kept at {tmp}")
        else:
            shutil.rmtree(tmp, ignore_errors=True)
    import_sha = repo.out("rev-parse", "HEAD")
    summary["import_commit"] = import_sha

    # 6. HANDOFF stamp commit: the import cannot name itself, so a second commit stamps it.
    summary["handoff_stamp"], summary["stamp_commit"] = None, None
    handoff = out / HANDOFF
    if handoff.is_file() and not handoff.is_symlink():
        new_text, old = stamp_handoff(handoff.read_text(encoding="utf-8"), import_sha, src_sha)
        if old:
            log(f"step 6: stamp {HANDOFF} at the import commit")
            handoff.write_bytes(new_text.encode("utf-8"))
            smsg = stamp_message(old, import_sha, src_sha)
            check_message(smsg, ascii_only=True)
            repo.run("add", "-f", "--", HANDOFF)
            repo.run("commit", "--quiet", "--no-verify", "-m", smsg)
            changed = repo.out("diff", "--name-only", "HEAD^", "HEAD").split()
            if changed != [HANDOFF]:
                raise VerifyError(f"stamp commit changed {changed}, expected only {HANDOFF}")
            summary["handoff_stamp"] = (old, import_sha)
            summary["stamp_commit"] = repo.out("rev-parse", "HEAD")
        elif (out / FRESHNESS).is_file():
            raise VerifyError(
                f"{HANDOFF} has no <!-- RIGHT-NOW-VERIFIED-AT: <sha> --> marker; "
                f"keep a private marker before cutover so step 6 can stamp it for {FRESHNESS}"
            )
    expect = f"{args.author_name} <{args.author_email}>"
    for sha in repo.out("rev-list", f"{tip}..main").split():
        check_message(repo.out("log", "-1", "--format=%B", sha))
        ident = repo.out("log", "-1", "--format=%an <%ae>|%cn <%ce>", sha)
        if ident != f"{expect}|{expect}":
            raise VerifyError(f"commit {sha} identity is {ident!r}, expected {expect!r}")
    n_top = len(cfg.picks) + 1 + (1 if summary["stamp_commit"] else 0)

    # 5 + 7. Witnesses, then isolation (after gc, so nothing fetched survives).
    merge_bases = {}
    for i, w in enumerate(cfg.witnesses):
        log(f"step 7: merge-base witness {w.name} ({w.url} {w.ref})")
        ref = f"refs/cutover/witness{i}"
        repo.fetch(w.url, w.ref, ref)
        mb = repo.run("merge-base", "main", ref, check=False).stdout.strip()
        repo.run("update-ref", "-d", ref)
        if not mb:
            raise VerifyError(f"no merge-base with {w.name}")
        merge_bases[w.name] = mb
    summary["merge_bases"] = merge_bases
    log("step 5: drop fetched objects and assert isolation")
    gc(repo)
    problems = assert_isolated(repo, cfg.lineage_base, n_top, src_sha)

    # 7. Content absences.
    if (out / "docs/archive").exists():
        problems.append("docs/archive/ is present")
    if (out / ".claude").exists():
        problems.append(".claude/ is present")
    for text in cfg.forbidden_text:
        hits = repo.run("grep", "-l", "-F", "-I", "-e", text, "main", "--", check=False).stdout.split()
        if hits:
            problems.append(f"forbidden text {text!r} in {hits[:5]}")
    status = repo.out("status", "--porcelain", "--ignored")
    if status:
        problems.append(f"working tree not clean after import: {status.splitlines()[:5]}")

    # 6 + 7. Checkers inside the built repo.
    log("step 6/7: run the manifest checkers and the HANDOFF freshness check in the built repo")
    checks = [run_checker(repo, c) for c in cfg.check_commands]
    if (out / FRESHNESS).is_file():
        checks.append(run_checker(repo, ["python3", FRESHNESS]))
    elif (out / HANDOFF).is_file():
        problems.append(f"{HANDOFF} ships but {FRESHNESS} does not")
    summary["checks"] = checks
    for c in checks:
        if c["returncode"] != 0:
            problems.append(f"checker failed: {c['command']}: {' / '.join(c['tail'])}")
    # Checkers must not leave anything behind either (including ignored __pycache__/*.pyc).
    dirty_after = repo.out("status", "--porcelain", "--ignored")
    if dirty_after:
        problems.append(f"a checker modified the working tree: {dirty_after.splitlines()[:5]}")
    problems += [p for p in assert_isolated(repo, cfg.lineage_base, n_top, src_sha)
                 if p not in problems]
    summary["problems"] = problems
    if problems:
        raise VerifyError("built repository failed verification:\n  " + "\n  ".join(problems))
    return summary


def print_summary(s: dict, public_url: str) -> None:
    f = s["files"]
    print("\n== public cutover summary ==")
    print(f"source (private)   {s['source_sha']}")
    print(f"lineage base       {s['lineage_base']}")
    print(f"lineage tip        {s['lineage_tip']}")
    print(f"import commit      {s['import_commit']}")
    print(f"files              export {f['export']} == committed {f['committed']} "
          f"(executable {f['executable']}, symlinks {f['symlinks']})")
    e = s["export"]
    print(f"export             {e['source_files']} -> {e['exported_files']} files, "
          f"{e['links_rewritten']} links rewritten, exporter checks "
          + ", ".join(f"{c.split('/')[-1]}={'PASS' if rc == 0 else 'FAIL'}" for c, rc in e["checks"]))
    if s["stamp_commit"]:
        old, new = s["handoff_stamp"]
        print(f"stamp commit       {s['stamp_commit']}")
        print(f"HANDOFF stamp      {old[:12]} (private) -> {new[:12]} (import commit)")
    print(f"commit date        {s['date']}")
    for name, mb in s["merge_bases"].items():
        print(f"merge-base         {name}: {mb}")
    for c in s["checks"]:
        print(f"built-repo check   {'PASS' if c['returncode'] == 0 else 'FAIL'}  {c['command']}")
    print("isolation          no tags, no remotes, only refs/heads/main, private source absent")
    print("\nNothing was pushed. To publish, the maintainer runs (by hand, after review):")
    print(f"  git -C {s['out']} remote add origin {public_url}")
    print(f"  git -C {s['out']} push origin main      # main only: never --tags, --all or --mirror")


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--out", required=True, type=Path, help="new repository directory (empty or absent)")
    ap.add_argument("--author-name", required=True, help="import author and committer name (no default)")
    ap.add_argument("--author-email", required=True, help="import author and committer email (no default)")
    ap.add_argument("--rev", default="origin/main", help="private source commit (default origin/main)")
    ap.add_argument("--repo", type=Path, default=None, help="private source repository (default: this checkout)")
    ap.add_argument("--manifest", type=Path, default=None,
                    help="manifest file (default: tools/public-export.toml at the source commit)")
    ap.add_argument("--remote", default="origin", help="the source commit must be on a branch of this remote")
    ap.add_argument("--date", default=None,
                    help="author/committer date for every commit this tool makes (cherry-pick "
                         "committer, import, stamp). Default: the private source commit's committer "
                         "date, so the same inputs always give the same SHAs")
    ap.add_argument("--allow-local-upstream", action="store_true",
                    help="accept file:// upstream URLs in [cutover] (unit-test fixtures only)")
    ap.add_argument("--public-url", default="git@github.com:khawkins98/sheepstation.git",
                    help="URL printed in the manual push commands (never used by this tool)")
    ap.add_argument("--keep-export", action="store_true", help="keep the temporary export directory")
    ap.add_argument("--dry-run", action="store_true",
                    help="resolve and validate everything local, print the plan, fetch and write nothing")
    args = ap.parse_args(argv)
    args.repo = (args.repo or HERE.parent).resolve()
    args.out = args.out.resolve()
    try:
        check_identity(args.author_name, args.author_email)
        src_sha = pe.git(args.repo, "rev-parse", "--verify", "--quiet", f"{args.rev}^{{commit}}").strip()
        refs = pe.remote_refs_containing(args.repo, src_sha, args.remote)
        if args.manifest:
            text = args.manifest.read_text()
        else:
            text = pe.git(args.repo, "show", f"{src_sha}:{pe.DEFAULT_MANIFEST}")
        cfg = parse_config(text, args.allow_local_upstream)
        # Determinism: never "now".  The source commit's committer date is fixed by the input.
        if not args.date:
            args.date = pe.git(args.repo, "log", "-1", "--format=%cI", src_sha).strip()
        # The private repo is whatever --remote points at (its fetch and push URLs).
        private_urls = (pe.git(args.repo, "remote", "get-url", "--all", args.remote).split()
                        + pe.git(args.repo, "remote", "get-url", "--push", "--all", args.remote).split())
        refuse_private_urls(cfg, private_urls)
        if args.out.exists() and any(args.out.iterdir()):
            raise CutoverError(f"output directory {args.out} is not empty")
    except (CutoverError, pe.ExportError, OSError) as e:
        print(f"public-cutover: ERROR {e}", file=sys.stderr)
        return 2
    log(f"source {src_sha} (on {', '.join(refs[:3])})")
    if args.dry_run:
        log(f"DRY RUN: would build {args.out}")
        log(f"  1. fetch {cfg.lineage_url} {cfg.lineage_base} (no tags), expect tree {cfg.lineage_base_tree}")
        for p in cfg.picks:
            log(f"  2. cherry-pick -x {p.commit} from {p.url}, expect tree {p.result_tree}")
        log(f"  3. public_export.py --check --strict --rev {src_sha}")
        log(f"  4. import commit as {args.author_name} <{args.author_email}>, git add -A -f, tree == export")
        log(f"  5. assert no tags/remotes/extra refs; private source object absent")
        log(f"  6. stamp commit: {HANDOFF} marker -> import commit; run {FRESHNESS}")
        log(f"  commit dates: {args.date}")
        for w in cfg.witnesses:
            log(f"  7. merge-base witness {w.name} ({w.url} {w.ref})")
        log(f"  7. checkers: {', '.join(' '.join(c) for c in cfg.check_commands) or 'none'}")
        return 0
    try:
        summary = cutover(args, cfg, src_sha, args.manifest)
    except VerifyError as e:
        print(f"public-cutover: FAIL {e}", file=sys.stderr)
        return 1
    except (CutoverError, pe.ExportError, OSError, subprocess.SubprocessError) as e:
        print(f"public-cutover: ERROR {e}", file=sys.stderr)
        return 2
    summary_path = args.out.with_name(args.out.name + ".cutover-summary.json")
    summary_path.write_text(json.dumps(summary, indent=2) + "\n")
    print_summary(summary, args.public_url)
    log(f"summary {summary_path}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
