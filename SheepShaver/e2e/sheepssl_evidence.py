"""SheepSSL qualification evidence: `[SHEEPSSL]` log parser, arm scorers, lane verdict (#3757).

Pure functions only: no emulator, VNC, network or file system. `run_sheepssl_922.py` feeds
them the emulator log, the host fixture's receipts and the browser window titles it read
through UIDUMP; `tests/test_sheepssl_922.py` pins every decision with mutation controls.

Vocabulary (HOW-WE-WORK "a zero proves nothing without a liveness witness"):

* VERIFIED: every witness the arm names was present and agreed.
* FAIL: a witness contradicts the claim (a bad site was relayed, a trusted site failed with
  a trust verdict, the browser showed the wrong page).
* UNMEASURED: a witness is missing, so the arm says nothing. In particular "no bridge line
  for this host" is UNMEASURED, not a pass of a negative arm and not a failure of a positive
  one: the stimulus may never have reached the guest's network stack.

Log formats are those of `SheepShaver/src/sheepssl/sheepssl_bridge.cpp` on PR #3749
(tip f2495cb41). Format facts the scorers rely on:

* Ken's logging rule (fe07a5d4c): a decrypted request is logged as
  `request="GET <site> /<first-segment>[/...]"`, the segment cut at 16 characters. Queries
  and later segments are never logged by default. Every arm therefore carries its fresh
  token as the FIRST path segment (`/tok-<8 digits>/...`, 12 characters) and matches it in
  clear. The lane does not set `NS_SHEEPSSL_LOG_URLS=1`: it qualifies the logging users get.
  The pre-fe07a5d4c form `request="GET /path"` and the full `request_line=` still parse.
* The state witness carries a tri-state source (`default(auto)`, `pref`, `env`, 4dc848f7d).
* The test-anchor hook (f2495cb41) prints `test_anchors=loaded count=N scope=.localhost
  sha256=<DER sha256 of the first anchor> (TEST ONLY ...)` or `test_anchors=refused ...`.
"""
from __future__ import annotations

import re
from dataclasses import dataclass, field
from typing import Iterable, Optional

VERIFIED = "VERIFIED"
FAIL = "FAIL"
UNMEASURED = "UNMEASURED"

LINE_RE = re.compile(r"^\[SHEEPSSL\] (.*?)\s*$", re.M)
KV_RE = re.compile(r'([A-Za-z_][A-Za-z0-9_]*)=("(?:[^"\\]|\\.)*"|\S*)')
CONN_RE = re.compile(r"^conn=(\d+)\s+(.*)$")

# Title the bridge's error page carries (sheepssl_bridge.cpp error_page()).
ERROR_TITLE_TRUST = "SheepStation: connection not trusted"
ERROR_TITLE_IO = "SheepStation: site not reached"
CA_PATH = "/sheepssl-ca.crt"


SEGMENT_MAX = 16  # sheepssl_policy.h kLogSegmentMax


def first_segment(target: str) -> str:
    """`/a/b?q` -> `/a`, cut like the bridge's `log_path_prefix()` (16 chars, then `...`)."""
    path = target.split("?", 1)[0].split("#", 1)[0]
    seg = path[1:] if path.startswith("/") else path
    seg = seg.split("/", 1)[0].split("%2F", 1)[0].split("%2f", 1)[0]
    return "/" + (seg[:SEGMENT_MAX] + "..." if len(seg) > SEGMENT_MAX else seg)


def _logged_segment(logged: str) -> str:
    """The first segment of a logged path prefix: `/tok-1/...` -> `/tok-1`; a cut `/abc...` stays."""
    if logged.endswith("/..."):
        logged = logged[:-4]
    return logged if logged.endswith("...") else first_segment(logged)


def _kv(text: str) -> dict[str, str]:
    out: dict[str, str] = {}
    for key, value in KV_RE.findall(text):
        if len(value) >= 2 and value[0] == value[-1] == '"':
            value = value[1:-1].replace('\\"', '"')
        out.setdefault(key, value)
    return out


def _int(value: Optional[str]) -> Optional[int]:
    try:
        return int(value) if value is not None else None
    except ValueError:
        return None


@dataclass
class Request:
    method: str
    segment: str      # first path segment as logged, e.g. "/tok-12345678"
    host: str
    seq: Optional[int]


@dataclass
class Conn:
    gen: int
    id: int
    route: Optional[str] = None
    dst: Optional[str] = None
    names: list[str] = field(default_factory=list)
    handshake_ok: bool = False
    handshake_failed: Optional[str] = None
    requests: list[Request] = field(default_factory=list)
    retries: list[str] = field(default_factory=list)
    upstream: Optional[dict] = None     # {"state": "verified"|"failed", "host", "reason", "bytes_to_guest"}
    outcome: Optional[dict] = None      # the outcome=... line's fields
    plain: Optional[dict] = None        # CA route: {"method", "path", "served"}
    lines: list[str] = field(default_factory=list)

    @property
    def key(self) -> tuple[int, int]:
        return (self.gen, self.id)


@dataclass
class Evidence:
    witnesses: list[dict] = field(default_factory=list)
    pki: list[dict] = field(default_factory=list)
    test_anchors: list[dict] = field(default_factory=list)
    conns: dict[tuple[int, int], Conn] = field(default_factory=dict)
    restarts: list[dict] = field(default_factory=list)
    budget_exhausted: bool = False
    refused_attaches: list[dict] = field(default_factory=list)
    simplify_witnesses: list[dict] = field(default_factory=list)  # `html_simplify=on|off source=...` (#47)
    line_count: int = 0

    @property
    def witness(self) -> Optional[dict]:
        return self.witnesses[-1] if self.witnesses else None

    def conn_lines(self) -> int:
        return sum(len(c.lines) for c in self.conns.values())

    def requests_for(self, host: str) -> list[tuple[Conn, Request]]:
        host = host.lower()
        return [(c, r) for c in self.conns.values() for r in c.requests if r.host.lower() == host]

    def attaches_naming(self, host: str) -> list[Conn]:
        host = host.lower()
        return [c for c in self.conns.values() if host in (n.lower() for n in c.names)]


def _split_request(value: str) -> tuple[str, str]:
    """`GET site /seg/...` (fe07a5d4c) or `GET /path` (before) -> (method, logged path)."""
    parts = value.split(" ")
    if len(parts) >= 3 and not parts[1].startswith("/"):
        return parts[0], parts[2]
    return parts[0], parts[1] if len(parts) > 1 else ""


def parse(log: str) -> Evidence:
    """Every `[SHEEPSSL]` line of one emulator log, grouped by (guest generation, conn id).

    Connection ids restart per process, not per generation, but a Restart line is kept as a
    generation boundary so a reused id after `restart` can never merge two connections.
    """
    ev = Evidence()
    gen = 1
    for match in LINE_RE.finditer(log):
        body = match.group(1)
        ev.line_count += 1
        conn_m = CONN_RE.match(body)
        if conn_m is None:
            fields = _kv(body)
            if body.startswith("state="):
                ev.witnesses.append(fields)
            elif body.startswith("pki_ready"):
                ev.pki.append(fields)
            elif body.startswith("test_anchors"):
                ev.test_anchors.append(fields)
            elif body.startswith("restart"):
                ev.restarts.append(fields)
                gen += 1
            elif body.startswith("log_budget_exhausted"):
                ev.budget_exhausted = True
            elif body.startswith("attach refused"):
                ev.refused_attaches.append(fields)
            elif body.startswith("html_simplify="):
                ev.simplify_witnesses.append(fields)
            continue
        cid = int(conn_m.group(1))
        rest = conn_m.group(2)
        conn = ev.conns.setdefault((gen, cid), Conn(gen=gen, id=cid))
        conn.lines.append(rest)
        fields = _kv(rest)
        if rest.startswith("attach "):
            conn.route = fields.get("route")
            conn.dst = fields.get("dst")
            names = fields.get("names", "-")
            conn.names = [] if names in ("", "-") else names.split(",")
        elif rest.startswith("local_handshake=ok"):
            conn.handshake_ok = True
        elif "request" in fields and not rest.startswith("plain_"):
            method, logged = _split_request(fields["request"])
            conn.requests.append(Request(method, _logged_segment(logged), fields.get("host", "-"),
                                         _int(fields.get("request_seq"))))
        elif "request_line" in fields and not rest.startswith("plain_"):
            # NS_SHEEPSSL_LOG_URLS=1: the full line.
            method, _, target = fields["request_line"].partition(" ")
            conn.requests.append(Request(method, first_segment(target.rsplit(" HTTP/", 1)[0]),
                                         fields.get("host", "-"), _int(fields.get("request_seq"))))
        elif rest.startswith("plain_"):
            if "plain_request" in fields:
                method, logged = _split_request(fields["plain_request"])
            else:
                method, _, logged = (fields.get("plain_request_line") or "").partition(" ")
                logged = logged.rsplit(" HTTP/", 1)[0]
            conn.plain = {"method": method, "path": logged.split("?")[0], "served": fields.get("served")}
        elif rest.startswith("upstream=retry"):
            conn.retries.append(fields.get("reason", ""))
        elif rest.startswith("upstream="):
            conn.upstream = {"state": fields.get("upstream"), "host": fields.get("host"),
                             "reason": fields.get("reason"),
                             "bytes_to_guest": _int(fields.get("upstream_bytes_to_guest"))}
        elif rest.startswith("outcome="):
            conn.outcome = fields
            if fields.get("outcome") == "local-handshake-failed":
                conn.handshake_failed = fields.get("ssl_error") or "failed"
    return ev


# ---------------------------------------------------------------- arms

@dataclass(frozen=True)
class Arm:
    name: str
    status: str
    reason: str = ""
    source: str = "local"          # local | public | engine | harness
    required: bool = True
    evidence: dict = field(default_factory=dict, compare=False)
    # A security finding (an untrusted site verified, relayed or reached) fails the lane even
    # from an optional arm; any other FAIL of an optional arm is reported but does not.
    security: bool = False

    def token(self) -> str:
        return f"{self.name}:{self.status}"

    def to_dict(self) -> dict:
        return {"name": self.name, "status": self.status, "reason": self.reason,
                "source": self.source, "required": self.required, "security": self.security,
                "evidence": self.evidence}


def score_state(ev: Evidence, *, expect_on: bool) -> Arm:
    """One `state=` witness that matches the arm's pinned pref.

    `not-built` (an emulator configured without --with-sheepssl) is UNMEASURED, never FAIL:
    it is the wrong binary for this lane, not a bridge defect.
    """
    name = "state"
    w = ev.witness
    if w is None:
        return Arm(name, UNMEASURED, "no [SHEEPSSL] state= witness (log missing or pre-#3749 binary)", "engine")
    rec = {"witness": w, "count": len(ev.witnesses)}
    if len(ev.witnesses) != 1:
        return Arm(name, UNMEASURED, f"{len(ev.witnesses)} state= witnesses; expected one per EtherInit",
                   "engine", evidence=rec)
    state, reason = w.get("state"), w.get("reason", "")
    # The lane pins `--sheepssl on|off`, so the witness must name the pref as its source.
    # `env` (an inherited NS_SHEEPSSL) or `default(auto)` means the pin did not decide this
    # run's state: the arm is then not the one claimed. `none` is the pre-tri-state spelling
    # of an off pref (#3749 before 4dc848f7d) and is accepted.
    source = w.get("source")
    if source is not None and source not in ("pref", "none"):
        return Arm(name, UNMEASURED, f"state decided by source={source}, not the pinned pref", "engine",
                   evidence=rec)
    if expect_on:
        if state == "on":
            return Arm(name, VERIFIED, f"state=on reason={reason}", "engine", evidence=rec)
        if reason in ("not-built", "init-failed", "backend-not-slirp", "network-off"):
            return Arm(name, UNMEASURED, f"bridge unavailable on this run: reason={reason}", "engine", evidence=rec)
        return Arm(name, FAIL, f"bridge off with the pref pinned on: reason={reason}", "engine", evidence=rec)
    if state == "off":
        if ev.conns or ev.pki:
            return Arm(name, FAIL, "state=off but the bridge logged connections or PKI", "engine", evidence=rec)
        return Arm(name, VERIFIED, f"state=off reason={reason}", "engine", evidence=rec)
    return Arm(name, FAIL, f"bridge on with the pref pinned off: reason={reason}", "engine", evidence=rec)


def run_identity(ev: Evidence, state_dir: str) -> Optional[str]:
    """None when the log's `pki_ready ca=` names THIS run's private state dir, else why not.

    The state dir is a fresh per-run directory, so a CA path inside it cannot come from any
    other run: it is the in-band token that the parsed log belongs to this run.
    """
    if not ev.pki:
        return "no pki_ready line"
    paths = [p.get("ca", "") for p in ev.pki]
    prefix = state_dir.rstrip("/") + "/"
    if not all(p.startswith(prefix) for p in paths):
        return f"pki_ready ca= is outside this run's state dir: {paths}"
    return None


def score_test_anchors(ev: Evidence, expected_sha256: Optional[str]) -> Arm:
    """The engine loaded THIS run's throwaway CA as a .localhost-only test anchor (f2495cb41).

    Required on every bridge-on run: without it the local trusted arms would be judged by
    plain system trust and could only fail. Missing, refused, or another CA (a different
    run's) is UNMEASURED. A scope other than `.localhost` is FAIL: the anchor must never be
    able to vouch for a real site.
    """
    name = "test-anchors"
    if not ev.test_anchors:
        return Arm(name, UNMEASURED, "no [SHEEPSSL] test_anchors= line (engine predates f2495cb41?)", "engine")
    last = ev.test_anchors[-1]
    rec = {"witness": last, "count": len(ev.test_anchors)}
    if last.get("test_anchors") != "loaded":
        return Arm(name, UNMEASURED, f"engine refused the anchor: {last.get('reason')}", "engine", evidence=rec)
    if last.get("scope") != ".localhost":
        return Arm(name, FAIL, f"anchor scope is {last.get('scope')!r}, not .localhost", "engine",
                   evidence=rec, security=True)
    if not expected_sha256 or last.get("sha256", "").lower() != expected_sha256.lower():
        return Arm(name, UNMEASURED, "engine loaded a different anchor than this run's CA", "engine", evidence=rec)
    return Arm(name, VERIFIED, f"loaded count={last.get('count')} scope=.localhost, this run's CA",
               "engine", evidence=rec)


def score_ca_served(ev: Evidence, driver: dict, *, browser: str) -> Arm:
    """CA install: the bridge served the DER CA AND the browser's own flow reached its end.

    Whether the install took effect is proven later, by the positive arm completing a local
    handshake without a certificate prompt; this arm proves only the stimulus and the flow.
    """
    name = "ca-install"
    served = [c for c in ev.conns.values()
              if c.route == "ca" and c.plain and c.plain.get("path") == CA_PATH and c.plain.get("served") == "ca-der"]
    rec = {"served_conns": [c.id for c in served], "driver": driver}
    if not served:
        return Arm(name, UNMEASURED, "bridge never served the CA (no plain_request /sheepssl-ca.crt served=ca-der)",
                   evidence=rec)
    if not driver.get("completed"):
        return Arm(name, UNMEASURED, f"{browser} CA flow did not reach its last step: {driver.get('stopped_at')}",
                   evidence=rec)
    return Arm(name, VERIFIED, f"served=ca-der x{len(served)}; {browser} flow completed", evidence=rec)


def _matching(ev: Evidence, host: str, segment: str) -> list[tuple[Conn, Request]]:
    return [(c, r) for c, r in ev.requests_for(host) if r.segment == segment]


def _window_keys(before: Optional[Iterable],
                 after: Optional[Iterable]) -> tuple[set[tuple], Optional[set[tuple]]]:
    seen = set() if before is None else {tuple(k) for k in before}
    until = None if after is None else {tuple(k) for k in after}
    return seen, until


def _in_window(conn: Conn, seen: set[tuple], until: Optional[set[tuple]]) -> bool:
    return conn.key not in seen and (until is None or conn.key in until)


def title_matches(title: Optional[str], expected: str) -> bool:
    if title is None:
        return False
    t = title.strip()
    for prefix in ("Netscape: ",):
        if t.startswith(prefix):
            t = t[len(prefix):]
    return t == expected


def fixture_requests(rows: Iterable[dict], host: str, path: Optional[str] = None) -> list[dict]:
    host = host.lower()
    return [r for r in rows if r.get("event") == "request" and (r.get("host") or "").lower().split(":")[0] == host
            and (path is None or r.get("path", "").split("?")[0] == path)]


def score_positive(ev: Evidence, *, name: str, host: str, path: str,
                   expected_title: str, title: Optional[str], fixture_rows: Optional[list] = None,
                   source: str = "local", required: bool = True,
                   conns_before: Optional[Iterable] = None,
                   conns_after: Optional[Iterable] = None) -> Arm:
    """A fresh-token page rendered at its original https:// URL through a verified upstream.

    Witnesses, all for THIS run's token: the bridge request (first path segment, in clear),
    `local_handshake=ok`, `upstream=verified`, `outcome=relayed` with bytes to the guest, the
    fixture's own receipt (local arms) and the browser's window title. Local arms need a 2xx;
    a public site may answer the token path with any status (example.com: 404 with its usual
    "Example Domain" page), which still proves a verified upstream answered this request.
    """
    segment = first_segment(path)
    rec: dict = {"host": host, "path": path, "segment": segment, "title": title}
    if ev.budget_exhausted:
        return Arm(name, UNMEASURED, "bridge per-connection log budget exhausted", source, required, rec)
    seen, until = _window_keys(conns_before, conns_after)
    matches = [(c, r) for c, r in _matching(ev, host, segment) if _in_window(c, seen, until)]
    if not matches:
        attached = [c for c in ev.attaches_naming(host) if _in_window(c, seen, until)]
        rec["attached_conns"] = [c.id for c in attached]
        if not attached:
            return Arm(name, UNMEASURED, "no bridge connection for the host: stimulus never reached the bridge",
                       source, required, rec)
        failed = [c.handshake_failed for c in attached if c.handshake_failed]
        if failed:
            return Arm(name, FAIL, f"local handshake failed ({failed[0]}): CA not accepted by the browser",
                       source, required, rec)
        return Arm(name, FAIL, "bridge attached but no request with this run's token arrived", source, required, rec)
    conn, req = matches[-1]
    rec.update(conn=conn.id, upstream=conn.upstream, outcome=conn.outcome, retries=conn.retries)
    if not conn.handshake_ok:
        return Arm(name, FAIL, "request logged without local_handshake=ok", source, required, rec)
    up = conn.upstream or {}
    if up.get("state") != "verified":
        reason = up.get("reason") or "no upstream line"
        if source == "public" and reason.startswith("io:"):
            return Arm(name, UNMEASURED, f"public upstream unreachable ({reason})", source, required, rec)
        return Arm(name, FAIL, f"upstream not verified: {reason}", source, required, rec)
    out = conn.outcome or {}
    status = out.get("status", "")
    status_re = r"HTTP/1\.[01] 2\d\d" if source == "local" else r"HTTP/1\.[01] \d\d\d"
    if out.get("outcome") != "relayed" or not re.match(status_re, status) \
            or (_int(out.get("bytes_to_guest")) or 0) <= 0:
        return Arm(name, FAIL, f"not relayed with a status and bytes to guest: {out}", source, required, rec)
    if fixture_rows is not None:
        rows = [r for r in fixture_requests(fixture_rows, host, path) if r.get("response_sent") and r.get("status") == 200]
        rec["fixture_rows"] = len(rows)
        if not rows:
            return Arm(name, FAIL, "bridge relayed, but the fixture has no sent response for this token",
                       source, required, rec)
    if title is None:
        return Arm(name, UNMEASURED, "bridge and fixture agree; browser window title unread", source, required, rec)
    if title_matches(title, ERROR_TITLE_TRUST) or title_matches(title, ERROR_TITLE_IO):
        return Arm(name, FAIL, f"browser shows the bridge error page: {title!r}", source, required, rec)
    if not title_matches(title, expected_title):
        return Arm(name, UNMEASURED, f"window title {title!r} is not {expected_title!r}", source, required, rec)
    return Arm(name, VERIFIED, f"conn {conn.id} relayed {status!r}; title matches", source, required, rec)


def score_trust_failure(ev: Evidence, *, name: str, host: str, path: str,
                        expected_reason: str, title: Optional[str], fixture_rows: Optional[list] = None,
                        source: str = "local", required: bool = True,
                        conns_before: Optional[Iterable] = None,
                        conns_after: Optional[Iterable] = None) -> Arm:
    """A site macOS refuses: error page, the exact trust verdict, and zero upstream bytes.

    `expected_reason` is exact (`trust:expired`) or a prefix ending in `(` for the
    `trust:rejected(<code>)` family. A transport failure (`io:*`) is UNMEASURED: the request
    never reached a trust decision. Any `upstream=verified` or relayed byte is FAIL.
    """
    segment = first_segment(path)
    rec: dict = {"host": host, "path": path, "segment": segment, "expected_reason": expected_reason,
                 "title": title}
    if ev.budget_exhausted:
        return Arm(name, UNMEASURED, "bridge per-connection log budget exhausted", source, required, rec)
    for conn, _req in ev.requests_for(host):
        up = conn.upstream or {}
        out = conn.outcome or {}
        if up.get("state") == "verified" or out.get("outcome") == "relayed":
            rec["conn"] = conn.id
            return Arm(name, FAIL, "an untrusted site was verified or relayed", source, required, rec,
                       security=True)
    if fixture_rows is not None:
        leaked = fixture_requests(fixture_rows, host)
        rec["fixture_requests"] = len(leaked)
        if leaked:
            return Arm(name, FAIL, f"{len(leaked)} HTTP request(s) reached the untrusted fixture", source,
                       required, rec, security=True)
    seen, until = _window_keys(conns_before, conns_after)
    matches = [(c, r) for c, r in _matching(ev, host, segment) if _in_window(c, seen, until)]
    if not matches:
        attached = [c for c in ev.attaches_naming(host) if _in_window(c, seen, until)]
        if not attached:
            return Arm(name, UNMEASURED, "no bridge connection for the host: stimulus never reached the bridge",
                       source, required, rec)
        return Arm(name, UNMEASURED, "bridge attached but no request with this run's token", source, required, rec)
    conn, _ = matches[-1]
    up = conn.upstream or {}
    rec.update(conn=conn.id, upstream=up, retries=conn.retries)
    reason = up.get("reason") or ""
    if up.get("state") != "failed":
        return Arm(name, UNMEASURED, "request logged but no upstream verdict line", source, required, rec)
    if up.get("bytes_to_guest") != 0:
        return Arm(name, FAIL, f"upstream_bytes_to_guest={up.get('bytes_to_guest')} on a failed upstream",
                   source, required, rec, security=True)
    if reason.startswith("io:"):
        return Arm(name, UNMEASURED, f"transport failure ({reason}); no trust verdict", source, required, rec)
    ok_reason = (reason.startswith(expected_reason) if expected_reason.endswith("(") else reason == expected_reason)
    if not ok_reason:
        return Arm(name, FAIL, f"trust verdict {reason!r}, expected {expected_reason!r}", source, required, rec)
    if title is None:
        return Arm(name, UNMEASURED, f"{reason}, 0 bytes; browser window title unread", source, required, rec)
    if not title_matches(title, ERROR_TITLE_TRUST):
        return Arm(name, FAIL, f"browser title {title!r} is not the error page", source, required, rec)
    return Arm(name, VERIFIED, f"{reason}, upstream_bytes_to_guest=0, error page shown", source, required, rec)


def score_plain(ev: Evidence, *, fixture_rows: list, host_port: str, path: str, expected_title: str,
                title: Optional[str], name: str = "plain-http") -> Arm:
    """Plain HTTP is untouched: the fixture sent this run's page, no bridge line names it."""
    rec = {"path": path, "title": title}
    rows = [r for r in fixture_rows if r.get("event") == "request" and r.get("path") == path
            and r.get("status") == 200 and r.get("response_sent")]
    rec["fixture_rows"] = len(rows)
    touched = [c.id for c in ev.conns.values() if c.dst == host_port]
    if touched:
        return Arm(name, FAIL, f"bridge attached plain HTTP connection(s) {touched}", "local", True, rec)
    if not rows:
        return Arm(name, UNMEASURED, "fixture never sent this run's plain page", "local", True, rec)
    if title is None:
        return Arm(name, UNMEASURED, "fixture sent the page; browser window title unread", "local", True, rec)
    if not title_matches(title, expected_title):
        return Arm(name, UNMEASURED, f"window title {title!r} is not {expected_title!r}", "local", True, rec)
    return Arm(name, VERIFIED, "fixture response sent, no bridge involvement, title matches", "local", True, rec)


def score_https_not_bridged(ev: Evidence, *, host: str, attempted: bool) -> Arm:
    """Bridge off: an https:// attempt produces no bridge line at all.

    Liveness: `attempted` must come from the driver (URL typed and submitted), and the state
    arm must say off; a missing attempt is UNMEASURED, because zero lines then means nothing.
    """
    name = "https-not-bridged"
    rec = {"host": host, "attempted": attempted, "conn_lines": ev.conn_lines()}
    if not attempted:
        return Arm(name, UNMEASURED, "https:// URL was not submitted", "local", True, rec)
    if ev.conns or ev.pki:
        return Arm(name, FAIL, "bridge handled a connection with the pref pinned off", "local", True, rec)
    return Arm(name, VERIFIED, "zero [SHEEPSSL] conn= lines after the https:// attempt", "local", True, rec)


# ---------------------------------------------------------------- #47 HTML simplifier

SIMPLIFY_ORIGINAL_MARKER = "sheepstation-original=1"  # sheepssl_simplify.h kOriginalMarker


# The lane's `--simplify` arm -> the witness it must produce (#47 slice 4). `default` sets
# neither the pref nor the env, so it measures the product default through the pref path;
# `off` sets the per-Mac pref key on the command line (`--sheepssl_simplify off`); `on` sets NS_SHEEPSSL_SIMPLIFY=1.
SIMPLIFY_EXPECTED = {"default": ("on", "default"), "on": ("on", "env"), "off": ("off", "pref")}


def score_simplify_state(ev: Evidence, *, expect: str) -> Arm:
    """The one `html_simplify=` lifecycle witness matches the lane's `--simplify` arm.

    A refused input (`env=refused` / `pref=refused`) is a FAIL: the lane never sends one, so it
    means an inherited or mistyped value reached the engine.
    """
    name = "simplify-state"
    rec = {"witnesses": ev.simplify_witnesses, "expect": expect}
    if len(ev.simplify_witnesses) != 1:
        return Arm(name, UNMEASURED, f"{len(ev.simplify_witnesses)} html_simplify= witnesses; expected one "
                   "(pre-#47-slice-3 binary?)", "engine", evidence=rec)
    w = ev.simplify_witnesses[0]
    want, want_source = SIMPLIFY_EXPECTED[expect]
    if "env" in w or "pref" in w:
        return Arm(name, FAIL, f"refused input on the witness: {w}", "engine", evidence=rec)
    if w.get("html_simplify") == want and w.get("source") == want_source:
        return Arm(name, VERIFIED, f"html_simplify={want} source={want_source}", "engine", evidence=rec)
    return Arm(name, FAIL, f"html_simplify={w.get('html_simplify')} source={w.get('source')}, "
               f"expected {want} source={want_source}", "engine", evidence=rec)


def _new_conns_for(ev: Evidence, host: str, segment: str, before: Iterable,
                   after: Optional[Iterable] = None) -> list[Conn]:
    """The arm's bridge connections for this host and token: not logged before the arm began and,
    when `after` (the keys logged when the arm's drive ended) is given, logged by then. Every arm
    on the ok host shares the token segment, so without the end bound a LATER arm's connection
    (say, the images page rewritten after View original) would be read as this arm's. Events a
    connection of the window logs later still count: the bound is on connections, not lines."""
    seen = {tuple(k) for k in before}
    until = None if after is None else {tuple(k) for k in after}
    out = []
    for c, _r in _matching(ev, host, segment):
        if c.key not in seen and (until is None or c.key in until) and c not in out:
            out.append(c)
    return out


def _simplify_events(conns: list[Conn]) -> list[str]:
    return [line for c in conns for line in c.lines if line.startswith("html_simplify=")]


def score_simplified(ev: Evidence, *, host: str, path: str, title: Optional[str], expected_title: str,
                     fixture_rows: Optional[list], conns_before: Iterable,
                     conns_after: Optional[Iterable] = None) -> Arm:
    """The fixture page went through a verified upstream and the bridge rewrote it (with a link).

    Witnesses: a NEW bridge connection (not one counted before this visit) for this run's host and
    token, carrying `html_simplify=rewritten ... link=1`; the fixture's sent 200 for the path; and
    the browser title. A `skipped` event or no event is a FAIL: the simplifier was on (scored by
    simplify-state) and this page is inside every bound.
    """
    name = "simplified"
    segment = first_segment(path)
    conns = _new_conns_for(ev, host, segment, conns_before, conns_after)
    events = _simplify_events(conns)
    rec: dict = {"host": host, "path": path, "title": title, "conns": [c.id for c in conns], "events": events}
    if ev.budget_exhausted:
        return Arm(name, UNMEASURED, "bridge per-connection log budget exhausted", "local", True, rec)
    if not conns:
        return Arm(name, UNMEASURED, "no new bridge connection for the host: stimulus never reached the bridge",
                   "local", True, rec)
    rewritten = [e for e in events if e.startswith("html_simplify=rewritten")]
    if not rewritten:
        return Arm(name, FAIL, f"page relayed without a rewrite: {events or 'no html_simplify event'}",
                   "local", True, rec)
    if " link=1" not in rewritten[-1]:
        return Arm(name, FAIL, "rewritten without a View original link", "local", True, rec)
    if fixture_rows is not None:
        rows = [r for r in fixture_requests(fixture_rows, host, path) if r.get("response_sent") and r.get("status") == 200]
        rec["fixture_rows"] = len(rows)
        if not rows:
            return Arm(name, FAIL, "rewritten, but the fixture has no sent response for the path", "local", True, rec)
    if not title_matches(title, expected_title):
        return Arm(name, UNMEASURED, f"window title {title!r} is not {expected_title!r}", "local", True, rec)
    # Later arms' connections are also "new" here (the window has no end), so name the
    # connection that carried the rewrite, not the last one.
    owner = [c for c in conns if rewritten[-1] in c.lines][-1]
    return Arm(name, VERIFIED, f"conn {owner.id}: {rewritten[-1]}", "local", True, rec)


def score_unsimplified(ev: Evidence, *, host: str, path: str, title: Optional[str], expected_title: str,
                       fixture_rows: Optional[list], conns_before: Iterable,
                     conns_after: Optional[Iterable] = None) -> Arm:
    """With the simplifier Off (the per-Mac pref), the same page is relayed untouched (#47 slice 4).

    Witnesses: a NEW bridge connection for this host and token with NO `html_simplify=` event at
    all (Off registers no transform, so not even `original` or `skipped` may appear); the
    fixture's sent 200 for the path; the browser title. Byte identity of what Off relays is the
    unit control in sheepssl_simplify_test.cpp; this arm shows the pref path reaches it live.
    """
    name = "unsimplified"
    segment = first_segment(path)
    conns = _new_conns_for(ev, host, segment, conns_before, conns_after)
    events = _simplify_events(conns)
    rec: dict = {"host": host, "path": path, "title": title, "conns": [c.id for c in conns], "events": events}
    if ev.budget_exhausted:
        return Arm(name, UNMEASURED, "bridge per-connection log budget exhausted", "local", True, rec)
    if not conns:
        return Arm(name, UNMEASURED, "no new bridge connection for the host: stimulus never reached the bridge",
                   "local", True, rec)
    if events:
        return Arm(name, FAIL, f"the simplifier ran although it is Off: {events}", "local", True, rec)
    if fixture_rows is not None:
        rows = [r for r in fixture_requests(fixture_rows, host, path) if r.get("response_sent") and r.get("status") == 200]
        rec["fixture_rows"] = len(rows)
        if not rows:
            return Arm(name, FAIL, "no fixture response for the path", "local", True, rec)
    if not title_matches(title, expected_title):
        return Arm(name, UNMEASURED, f"window title {title!r} is not {expected_title!r}", "local", True, rec)
    return Arm(name, VERIFIED, f"conn {conns[-1].id}: relayed with no html_simplify event", "local", True, rec)


def score_view_original(ev: Evidence, *, host: str, path: str, title: Optional[str], expected_title: str,
                        fixture_rows: Optional[list], conns_before: Iterable,
                        conns_after: Optional[Iterable] = None, method: str) -> Arm:
    """View original fetched the same page unsimplified, and the site never saw the marker.

    Witnesses: a NEW bridge connection for this host and token logging `html_simplify=original`
    and no `html_simplify=rewritten`; no fixture request path holds the marker (the bridge
    stripped it); a fixture 200 for the plain path; the browser title. VERIFIED needs
    `method == "click"`: the arm claims the banner's link works. When the lane could not find the
    link and typed the marker URL instead, every other witness is still checked (a FAIL stays a
    FAIL) but the arm is UNMEASURED: typing proves the marker, not the link.
    """
    name = "view-original"
    segment = first_segment(path)
    conns = _new_conns_for(ev, host, segment, conns_before, conns_after)
    events = _simplify_events(conns)
    rec: dict = {"host": host, "path": path, "title": title, "conns": [c.id for c in conns], "events": events,
                 "method": method}
    leaked = [r.get("path") for r in (fixture_rows or []) if SIMPLIFY_ORIGINAL_MARKER in (r.get("path") or "")]
    if leaked:
        rec["leaked"] = leaked
        return Arm(name, FAIL, "the opt-out marker reached the site", "local", True, rec)
    if ev.budget_exhausted:
        return Arm(name, UNMEASURED, "bridge per-connection log budget exhausted", "local", True, rec)
    if not conns:
        return Arm(name, UNMEASURED, "no new bridge connection for the host after View original", "local", True, rec)
    if "html_simplify=original" not in events:
        return Arm(name, FAIL, f"no html_simplify=original on the View original request: {events}",
                   "local", True, rec)
    if any(e.startswith("html_simplify=rewritten") for e in events):
        return Arm(name, FAIL, "the View original page was simplified anyway", "local", True, rec)
    if fixture_rows is not None:
        rows = [r for r in fixture_requests(fixture_rows, host, path) if r.get("response_sent") and r.get("status") == 200]
        rec["fixture_rows"] = len(rows)
        if not rows:
            return Arm(name, FAIL, "no fixture response for the plain path", "local", True, rec)
    if not title_matches(title, expected_title):
        return Arm(name, UNMEASURED, f"window title {title!r} is not {expected_title!r}", "local", True, rec)
    owner = [c for c in conns if "html_simplify=original" in c.lines][-1]
    if method != "click":
        return Arm(name, UNMEASURED, f"conn {owner.id}: the marker URL works, but it was {method}, not reached "
                   "through the banner link", "local", True, rec)
    return Arm(name, VERIFIED, f"conn {owner.id}: html_simplify=original, relayed unsimplified ({method})",
               "local", True, rec)


def score_images(ev: Evidence, *, host: str, path: str, title: Optional[str], expected_title: str,
                 fixture_rows: Optional[list], conns_before: Iterable,
                 conns_after: Optional[Iterable] = None, pixels: Optional[dict],
                 images: dict) -> Arm:
    """WebP images on a simplified page were converted by the bridge and drawn (#47 slice 5).

    `images` maps each fixture image to {"in": "WxH", "to": "jpeg"|"png", "expected_px",
    "required"}; `pixels` counts each image's colour in the page window's crop. Witnesses, per
    required image: an `image_convert=rewritten from=webp to=<to> ... in=<in>` event on a NEW
    bridge connection for this host and token, and at least half its area in its colour in the
    crop (the browser drew it). Also: the page itself was simplified with no image turned into
    alt text (`images_to_alt=0`), the fixture sent the images, and the title. Converted but not
    drawn is a FAIL. An optional image (the PNG with alpha) is reported, never scored.
    """
    name = "images"
    segment = first_segment(path)
    conns = _new_conns_for(ev, host, segment, conns_before, conns_after)
    events = [line for c in conns for line in c.lines if line.startswith("image_convert=")]
    pages = [e for e in _simplify_events(conns) if e.startswith("html_simplify=rewritten")]
    rec: dict = {"host": host, "path": path, "title": title, "conns": [c.id for c in conns], "events": events,
                 "page_events": pages, "pixels": pixels, "images": images}
    if ev.budget_exhausted:
        return Arm(name, UNMEASURED, "bridge per-connection log budget exhausted", "local", True, rec)
    if not conns:
        return Arm(name, UNMEASURED, "no new bridge connection for the host: stimulus never reached the bridge",
                   "local", True, rec)
    if not pages:
        return Arm(name, FAIL, "the images page was not simplified", "local", True, rec)
    if " images_to_alt=0 " not in pages[0] + " ":
        return Arm(name, FAIL, f"the simplifier turned an image into alt text: {pages[0]}", "local", True, rec)
    notes, missing, undrawn = [], [], []
    for img, want in images.items():
        hit = any(e.startswith("image_convert=rewritten") and f" from=webp to={want['to']} " in e
                  and f" in={want['in']} " in e for e in events)
        count = pixels.get(img, 0) if pixels is not None else None
        drawn = count is not None and want["expected_px"] > 0 and count * 2 >= want["expected_px"]
        notes.append(f"{img}:{'converted' if hit else 'not-converted'}/{'?' if count is None else count}px")
        if want.get("required"):
            if not hit:
                missing.append(img)
            elif not drawn:
                undrawn.append(img)
    detail = " ".join(notes)
    if missing:
        return Arm(name, FAIL, f"not converted: {missing}; events {events}", "local", True, rec)
    if fixture_rows is not None:
        rows = [r for r in fixture_rows if r.get("event") == "request" and (r.get("host") or "").lower() == host.lower()
                and (r.get("path") or "").startswith(segment + "/img/") and r.get("response_sent")
                and r.get("status") == 200]
        rec["fixture_rows"] = len(rows)
        if len(rows) < sum(1 for w in images.values() if w.get("required")):
            return Arm(name, FAIL, "converted, but the fixture sent fewer images than required", "local", True, rec)
    if not title_matches(title, expected_title):
        return Arm(name, UNMEASURED, f"window title {title!r} is not {expected_title!r}", "local", True, rec)
    if pixels is None:
        return Arm(name, UNMEASURED, f"converted ({detail}), but no page-window crop to check drawing",
                   "local", True, rec)
    if undrawn:
        return Arm(name, FAIL, f"converted but not drawn: {undrawn} ({detail})", "local", True, rec)
    return Arm(name, VERIFIED, detail, "local", True, rec)

# ---------------------------------------------------------------- verdict

def lane_verdict(arms: list[Arm], refusals: list[str]) -> str:
    """PASS only when every required arm is VERIFIED and nothing refused the run.

    A FAIL of a required arm, or a security FAIL of any arm, fails the lane: an optional public
    arm that relayed an untrusted site is still a defect. Other FAILs of optional (public)
    arms are reported only, so a flaky public site cannot fail the lane. A refusal (wrong run,
    harness fault) is UNMEASURED.
    """
    if any(a.status == FAIL and (a.required or a.security) for a in arms):
        return "FAIL"
    if refusals:
        return "UNMEASURED"
    required = [a for a in arms if a.required]
    if not required or any(a.status != VERIFIED for a in required):
        return "UNMEASURED"
    return "PASS"


def verdict_line(verdict: str, *, browser: str, bridge: str, trust: str, arms: list[Arm],
                 artifacts: str, extra: str = "") -> str:
    tokens = ",".join(a.token() + ("" if a.required else "(info)") for a in arms)
    tail = f" {extra}" if extra else ""
    return (f"SHEEPSSL-922-VERDICT: {verdict} browser={browser} bridge={bridge} trust={trust} "
            f"arms={tokens or '-'}{tail} artifacts={artifacts}")
