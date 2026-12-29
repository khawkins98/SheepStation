"""SheepSSL qualification lane (#3757): parser, scorers, verdict and fixture; no guest boots.

Log lines below copy the exact shapes of PR #3749's bridge at f2495cb41 (request lines log
only method, site and first path segment, fe07a5d4c; the test-anchor witness), with hosts
and tokens replaced by this file's. Each scorer test pairs the passing input with mutations
that must not pass.
"""
from __future__ import annotations

import json
import socket
import ssl
from datetime import datetime, timezone
from pathlib import Path
from queue import Queue
from types import SimpleNamespace

import pytest

import run_sheepssl_922 as lane
import sheepssl_evidence as sx
import sheepssl_fixture as fx

TOKEN = "12345678"
NAMES = fx.RunNames(TOKEN)
OK = NAMES.host("ok")
EXP = NAMES.host("expired")
SEG = NAMES.segment()
STATE_DIR = "/tmp/run-a/sheepssl-state-x"
CA_SHA = "ab" * 32

HEAD = [
    f"[SHEEPSSL] test_anchors=loaded count=1 scope=.localhost sha256={CA_SHA} (TEST ONLY: NS_SHEEPSSL_TEST_ANCHORS)",
    f"[SHEEPSSL] pki_ready ms=46 ca={STATE_DIR}/sheepssl-ca.pem tls=gnutls-3.8.14",
    "[SHEEPSSL] state=on reason=pref source=pref backend=slirp ca_url=http://10.0.2.2:4430/sheepssl-ca.crt "
    "max_conns=32 handshake_idle_s=300 stall_s=300",
    "[SHEEPSSL] conn=2 attach route=ca dst=10.0.2.2:4430 names=- live=1",
    '[SHEEPSSL] conn=2 plain_request="GET 10.0.2.2 /sheepssl-ca.crt" served=ca-der bytes=1014',
]


def positive_lines(cid=4, host=OK, logged=SEG + "/...", status="HTTP/1.0 200 OK", verdict="verified",
                   bytes_to_guest=312):
    up = (f"[SHEEPSSL] conn={cid} upstream=verified host={host} connect_ms=12" if verdict == "verified" else
          f"[SHEEPSSL] conn={cid} upstream=failed host={host} reason={verdict} connect_ms=9 policy=page "
          "upstream_bytes_to_guest=0")
    return [
        f"[SHEEPSSL] conn={cid} attach route=tls dst=127.0.0.1:443 names={host} live=1",
        f"[SHEEPSSL] conn={cid} client_hello legacy_version=0x0300 sslv2_format=1 ciphers=RC4-MD5 "
        "session_id_len=0 sni=0 supported_max=0x0000 scope=bridge",
        f"[SHEEPSSL] conn={cid} leaf_names=1 issue_ms=0.74",
        f"[SHEEPSSL] conn={cid} local_handshake=ok version=SSLv3 cipher=RC4-MD5 resumed=0 handshake_ms=16",
        f'[SHEEPSSL] conn={cid} request="GET {host} {logged}" host={host} host_in_leaf=1 request_seq=1',
        up,
        *([f'[SHEEPSSL] conn={cid} outcome=relayed status="{status}" bytes_to_upstream=120 '
           f"bytes_to_guest={bytes_to_guest} requests=1"] if verdict == "verified" else []),
    ]


def log(*lines):
    return "\n".join(["boot noise", *HEAD, *lines, "[CUDA] tail"]) + "\n"


FIXTURE_OK = [{"event": "request", "host": OK, "path": NAMES.path("ok"), "status": 200, "response_sent": True}]


# ---------------------------------------------------------------- parser

def test_first_segment_matches_the_bridge_log_rule():
    assert sx.first_segment("/tok-12345678/ok?q=1") == "/tok-12345678"
    assert sx.first_segment("/") == "/"
    assert sx.first_segment("/a%2Fb/c") == "/a"
    assert sx.first_segment("/abcdefghijklmnopqrst/x") == "/abcdefghijklmnop..."
    assert len(SEG) - 1 <= sx.SEGMENT_MAX  # the token always survives the 16-char cut


def test_parse_groups_lines_by_connection_and_reads_every_field():
    ev = sx.parse(log(*positive_lines()))
    assert ev.witness["state"] == "on" and ev.witness["reason"] == "pref"
    ca = ev.conns[(1, 2)]
    assert ca.route == "ca" and ca.plain == {"method": "GET", "path": "/sheepssl-ca.crt", "served": "ca-der"}
    c = ev.conns[(1, 4)]
    assert c.dst == "127.0.0.1:443" and c.names == [OK] and c.handshake_ok
    assert (c.requests[0].segment, c.requests[0].host, c.requests[0].method) == (SEG, OK, "GET")
    assert c.upstream == {"state": "verified", "host": OK, "reason": None, "bytes_to_guest": None}
    assert c.outcome["status"] == "HTTP/1.0 200 OK" and c.outcome["bytes_to_guest"] == "312"
    assert ev.test_anchors[0]["sha256"] == CA_SHA


def test_parse_tolerates_older_and_full_url_formats():
    ev = sx.parse("[SHEEPSSL] state=on reason=default source=default(auto) backend=slirp extra=1\n"
                  '[SHEEPSSL] conn=7 request_line="GET /tok-1/p?q HTTP/1.0" host=example.com request_seq=1\n'
                  '[SHEEPSSL] conn=8 request="GET /tok-2" query_len=0 host=example.com request_seq=1\n'
                  '[SHEEPSSL] conn=9 plain_request="GET /sheepssl-ca.crt" query_len=0 served=ca-der\n')
    assert ev.witness["source"] == "default(auto)"
    assert ev.conns[(1, 7)].requests[0].segment == "/tok-1"
    assert ev.conns[(1, 8)].requests[0].segment == "/tok-2"
    assert ev.conns[(1, 9)].plain["path"] == "/sheepssl-ca.crt"


def test_restart_starts_a_new_generation_so_reused_ids_never_merge():
    ev = sx.parse(log(*positive_lines(cid=4), "[SHEEPSSL] restart generation=2 closed=0 still_live=0 "
                      "waited_ms=0 dns_addresses_forgotten=1", *positive_lines(cid=4, host=EXP)))
    assert set(ev.conns) >= {(1, 4), (2, 4)}
    assert ev.conns[(2, 4)].requests[0].host == EXP


# ---------------------------------------------------------------- state / identity / anchors

def test_state_arm_on_off_and_wrong_binary():
    assert sx.score_state(sx.parse(log()), expect_on=True).status == sx.VERIFIED
    assert sx.score_state(sx.parse(log()), expect_on=False).status == sx.FAIL
    off = "[SHEEPSSL] state=off reason=pref-off source=pref backend=slirp\n"
    assert sx.score_state(sx.parse(off), expect_on=False).status == sx.VERIFIED
    assert sx.score_state(sx.parse(off), expect_on=True).status == sx.FAIL
    old_off = "[SHEEPSSL] state=off reason=pref-off source=none backend=slirp\n"
    assert sx.score_state(sx.parse(old_off), expect_on=False).status == sx.VERIFIED
    notbuilt = "[SHEEPSSL] state=off reason=not-built source=pref backend=slirp\n"
    assert sx.score_state(sx.parse(notbuilt), expect_on=True).status == sx.UNMEASURED
    assert sx.score_state(sx.parse(""), expect_on=True).status == sx.UNMEASURED
    assert sx.score_state(sx.parse(off + "\n".join(positive_lines())), expect_on=False).status == sx.FAIL
    assert sx.score_state(sx.parse(log() + HEAD[2] + "\n"), expect_on=True).status == sx.UNMEASURED
    for line in ("[SHEEPSSL] state=off reason=default-off(auto) source=default(auto) backend=slirp\n",
                 "[SHEEPSSL] state=off reason=env-off source=env backend=slirp\n"):
        assert sx.score_state(sx.parse(line), expect_on=False).status == sx.UNMEASURED
    env_on = log().replace("reason=pref source=pref", "reason=env source=env")
    assert sx.score_state(sx.parse(env_on), expect_on=True).status == sx.UNMEASURED


def test_run_identity_refuses_a_log_from_another_run():
    assert sx.run_identity(sx.parse(log()), STATE_DIR) is None
    assert sx.run_identity(sx.parse(log()), "/tmp/run-b/sheepssl-state-y") is not None
    assert sx.run_identity(sx.parse(log()), STATE_DIR + "-x") is not None  # prefix, not substring
    assert sx.run_identity(sx.parse(""), STATE_DIR) is not None


def test_test_anchor_witness_is_required_and_bound_to_this_run():
    assert sx.score_test_anchors(sx.parse(log()), CA_SHA).status == sx.VERIFIED
    assert sx.score_test_anchors(sx.parse(log()), CA_SHA.upper()).status == sx.VERIFIED
    assert sx.score_test_anchors(sx.parse(log()), "cd" * 32).status == sx.UNMEASURED   # another run's CA
    assert sx.score_test_anchors(sx.parse(log()), None).status == sx.UNMEASURED
    assert sx.score_test_anchors(sx.parse(log().replace(HEAD[0], "")), CA_SHA).status == sx.UNMEASURED
    refused = "[SHEEPSSL] test_anchors=refused reason=unreadable (no anchors in use; ...)\n"
    assert sx.score_test_anchors(sx.parse(refused), CA_SHA).status == sx.UNMEASURED
    wide = sx.score_test_anchors(sx.parse(log().replace("scope=.localhost", "scope=*")), CA_SHA)
    assert wide.status == sx.FAIL and wide.security


# ---------------------------------------------------------------- CA install

def test_ca_install_needs_the_served_der_and_a_completed_flow():
    ev = sx.parse(log())
    assert sx.score_ca_served(ev, {"completed": True}, browser="ie5").status == sx.VERIFIED
    assert sx.score_ca_served(ev, {"completed": False, "stopped_at": "x"}, browser="ie5").status == sx.UNMEASURED
    for bad in (HEAD[4].replace("served=ca-der", "served=index"),
                HEAD[4].replace("/sheepssl-ca.crt", "/"), ""):
        ev = sx.parse("\n".join([*HEAD[:4], bad]))
        assert sx.score_ca_served(ev, {"completed": True}, browser="ie5").status == sx.UNMEASURED


# ---------------------------------------------------------------- positive

def pos(text, title=NAMES.title("ok"), rows=FIXTURE_OK, path=NAMES.path("ok"), source="local",
        host=OK, expected=NAMES.title("ok")):
    return sx.score_positive(sx.parse(text), name="positive", host=host, path=path,
                             expected_title=expected, title=title, fixture_rows=rows, source=source)


def test_positive_verified_only_with_every_witness():
    good = log(*positive_lines())
    assert pos(good).status == sx.VERIFIED
    assert pos(good, title="Netscape: " + NAMES.title("ok")).status == sx.VERIFIED
    assert pos(good, title=None).status == sx.UNMEASURED
    assert pos(good, title="Example Domain").status == sx.UNMEASURED
    assert pos(good, title=sx.ERROR_TITLE_TRUST).status == sx.FAIL
    assert pos(good, rows=[]).status == sx.FAIL
    assert pos(good, rows=[{**FIXTURE_OK[0], "response_sent": False}]).status == sx.FAIL
    assert pos(log(*positive_lines(status="HTTP/1.0 404 Not Found"))).status == sx.FAIL
    assert pos(log(*positive_lines(bytes_to_guest=0))).status == sx.FAIL
    assert pos(log(*positive_lines(verdict="trust:rejected(-25318)"))).status == sx.FAIL
    no_hs = [ln for ln in positive_lines() if "local_handshake" not in ln]
    assert pos(log(*no_hs)).status == sx.FAIL
    assert pos(log(*positive_lines(logged="/tok-87654321/..."))).status == sx.FAIL  # not this run's token
    assert pos(log()).status == sx.UNMEASURED            # stimulus never reached the bridge
    failed_hs = [positive_lines()[0], "[SHEEPSSL] conn=4 outcome=local-handshake-failed ssl_error=-110 detail=x"]
    assert pos(log(*failed_hs)).status == sx.FAIL
    assert pos(good + "[SHEEPSSL] log_budget_exhausted lines=4000 x\n").status == sx.UNMEASURED


def test_public_positive_accepts_any_status_from_a_verified_upstream():
    def public(text, title="Example Domain"):
        return pos(text, title=title, rows=None, path=SEG + "/", source="public", host="example.com",
                   expected="Example Domain")
    lines = positive_lines(host="example.com", status="HTTP/1.1 404 Not Found")
    assert public(log(*lines)).status == sx.VERIFIED
    assert public(log(*positive_lines(host="example.com", verdict="io:-9816"))).status == sx.UNMEASURED
    assert public(log(*positive_lines(host="example.com", logged="/"))).status == sx.FAIL
    # A local arm still needs 2xx.
    assert pos(log(*positive_lines(status="HTTP/1.1 404 Not Found"))).status == sx.FAIL


# ---------------------------------------------------------------- trust failures

def trust(text, title=sx.ERROR_TITLE_TRUST, rows=(), expected="trust:expired", host=EXP, source="local"):
    return sx.score_trust_failure(sx.parse(text), name="expired", host=host, path=NAMES.path("expired"),
                                  expected_reason=expected, title=title,
                                  fixture_rows=None if rows is None else list(rows), source=source)


def test_trust_failure_needs_exact_verdict_zero_bytes_and_error_page():
    good = log(*positive_lines(host=EXP, verdict="trust:expired"))
    assert trust(good).status == sx.VERIFIED
    assert trust(good, title="Netscape: " + sx.ERROR_TITLE_TRUST).status == sx.VERIFIED
    assert trust(good, title=None).status == sx.UNMEASURED
    assert trust(good, title=NAMES.title("expired")).status == sx.FAIL
    assert trust(good, expected="trust:wrong-name").status == sx.FAIL
    reached = trust(good, rows=[{"event": "request", "host": EXP, "path": NAMES.path("expired")}])
    assert reached.status == sx.FAIL and reached.security
    leaked = trust(good.replace("upstream_bytes_to_guest=0", "upstream_bytes_to_guest=5"))
    assert leaked.status == sx.FAIL and leaked.security
    relayed = trust(log(*positive_lines(host=EXP)))
    assert relayed.status == sx.FAIL and relayed.security
    assert trust(log(*positive_lines(host=EXP, verdict="io:-9816"))).status == sx.UNMEASURED
    assert trust(log()).status == sx.UNMEASURED


def test_trust_failure_prefix_family_for_untrusted():
    host = NAMES.host("untrusted")
    text = log(*positive_lines(host=host, verdict="trust:rejected(-67843)"))
    assert trust(text, expected="trust:rejected(", host=host).status == sx.VERIFIED
    assert trust(text, expected="trust:rejected(-25318)", host=host).status == sx.FAIL


# ---------------------------------------------------------------- plain / bridge off

def test_plain_control_and_bridge_off():
    rows = [{"event": "request", "path": NAMES.path("plain"), "status": 200, "response_sent": True}]
    args = dict(host_port="10.0.2.2:50000", path=NAMES.path("plain"), expected_title=NAMES.title("plain"))
    ev = sx.parse(log())
    assert sx.score_plain(ev, fixture_rows=rows, title=NAMES.title("plain"), **args).status == sx.VERIFIED
    assert sx.score_plain(ev, fixture_rows=[], title=NAMES.title("plain"), **args).status == sx.UNMEASURED
    assert sx.score_plain(ev, fixture_rows=rows, title=None, **args).status == sx.UNMEASURED
    touched = sx.parse(log("[SHEEPSSL] conn=9 attach route=tls dst=10.0.2.2:50000 names=- live=1"))
    assert sx.score_plain(touched, fixture_rows=rows, title=NAMES.title("plain"), **args).status == sx.FAIL
    off = sx.parse("[SHEEPSSL] state=off reason=pref-off source=pref backend=slirp\n")
    assert sx.score_https_not_bridged(off, host=OK, attempted=True).status == sx.VERIFIED
    assert sx.score_https_not_bridged(off, host=OK, attempted=False).status == sx.UNMEASURED
    assert sx.score_https_not_bridged(ev, host=OK, attempted=True).status == sx.FAIL


# ---------------------------------------------------------------- verdict

def test_lane_verdict_refuses_missing_witnesses_and_fails_only_on_required_or_security():
    v = sx.Arm("a", sx.VERIFIED)
    assert sx.lane_verdict([v, sx.Arm("b", sx.VERIFIED)], []) == "PASS"
    assert sx.lane_verdict([v, sx.Arm("b", sx.UNMEASURED)], []) == "UNMEASURED"
    assert sx.lane_verdict([v, sx.Arm("b", sx.FAIL)], []) == "FAIL"
    assert sx.lane_verdict([v, sx.Arm("b", sx.UNMEASURED, required=False)], []) == "PASS"
    # A flaky optional public arm reports FAIL but cannot fail the lane...
    assert sx.lane_verdict([v, sx.Arm("p", sx.FAIL, source="public", required=False)], []) == "PASS"
    # ...unless it is a security finding.
    assert sx.lane_verdict([v, sx.Arm("p", sx.FAIL, required=False, security=True)], []) == "FAIL"
    assert sx.lane_verdict([v], ["log is not this run's"]) == "UNMEASURED"
    assert sx.lane_verdict([], []) == "UNMEASURED"
    assert sx.lane_verdict([sx.Arm("b", sx.UNMEASURED, required=False)], []) == "UNMEASURED"
    line = sx.verdict_line("PASS", browser="navigator", bridge="on", trust="local-anchor",
                           arms=[v, sx.Arm("p", sx.UNMEASURED, required=False)], artifacts="/x")
    assert line.startswith("SHEEPSSL-922-VERDICT: PASS browser=navigator bridge=on trust=local-anchor ")
    assert "arms=a:VERIFIED,p:UNMEASURED(info)" in line


# ---------------------------------------------------------------- fixture

def test_tokens_and_names():
    assert fx.valid_token(fx.new_token())
    for bad in ("01234567", "1234567", "123456789", "1234567a", "", None):
        assert not fx.valid_token(bad)
    with pytest.raises(ValueError):
        fx.RunNames("1")
    assert NAMES.host("ok") == f"ok-{TOKEN}.sheepssl.localhost"
    assert NAMES.path("ok") == f"/tok-{TOKEN}/ok" and sx.first_segment(NAMES.path("ok")) == SEG
    assert NAMES.arm_for_host(NAMES.host("expired").upper() + ":443") == "expired"
    assert NAMES.arm_for_host(f"ok-87654321.{fx.DOMAIN}") is None
    with pytest.raises(ValueError):
        NAMES.host("plain")


def test_loopback_predicate():
    for addr in ("127.0.0.1", "127.9.9.9", "::1", "::ffff:127.0.0.1"):
        assert fx.is_loopback(addr)
    for addr in ("10.0.2.15", "192.168.1.2", "::ffff:10.0.0.1", "fe80::1", "garbage"):
        assert not fx.is_loopback(addr)


@pytest.fixture(scope="module")
def pki(tmp_path_factory):
    try:
        return fx.Pki.create(tmp_path_factory.mktemp("pki"), NAMES)
    except fx.FixtureUnavailable as exc:
        pytest.skip(str(exc))


def _get(port, host, path, ca):
    ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    ctx.load_verify_locations(cafile=str(ca))
    with socket.create_connection(("127.0.0.1", port), timeout=5) as raw:
        with ctx.wrap_socket(raw, server_hostname=host) as conn:
            conn.sendall(f"GET {path} HTTP/1.0\r\nHost: {host}\r\n\r\n".encode())
            data = b""
            while chunk := conn.recv(4096):
                data += chunk
            return data


def test_pki_private_modes_and_dates(pki):
    assert (pki.root.stat().st_mode & 0o777) == 0o700
    for _cert, key in pki.leaves.values():
        assert (key.stat().st_mode & 0o777) == 0o600
    rec = pki.receipt()
    assert set(rec["leaves"]) == set(fx.LOCAL_ARMS) and len(rec["ca_sha256"]) == 64
    assert "BEGIN" not in str(rec)  # receipts carry fingerprints only, never key or cert bytes
    der = ssl.PEM_cert_to_DER_cert(pki.leaves["expired"][0].read_text())
    assert b"200201000000Z" in der and datetime.now(timezone.utc).year > 2020


def test_ca_sha256_is_what_the_engine_logs(pki):
    # The engine logs SHA-256 over the first anchor's DER (sheepssl_upstream.cpp CC_SHA256).
    import hashlib
    der = ssl.PEM_cert_to_DER_cert(Path(pki.ca_pem).read_text())
    assert pki.ca_sha256 == hashlib.sha256(der).hexdigest()


def test_fixture_serves_each_leaf_by_sni_and_records_receipts(pki, tmp_path, monkeypatch):
    receipts = tmp_path / "tls.jsonl"
    srv = fx.TlsFixture(NAMES, pki, port=0, addresses=("127.0.0.1",), receipts=receipts)
    serve = srv._serve
    completed = Queue()

    def serve_and_signal(raw, peer):
        serve(raw, peer)
        completed.put(None)

    monkeypatch.setattr(srv, "_serve", serve_and_signal)
    with srv:
        srv.health(pki.ca_pem)
        reply = _get(srv.port, OK, NAMES.path("ok"), pki.ca_pem)
        assert reply.startswith(b"HTTP/1.0 200") and NAMES.title("ok").encode() in reply
        assert _get(srv.port, OK, NAMES.path("expired"), pki.ca_pem).startswith(b"HTTP/1.0 404")
        with pytest.raises(ssl.SSLCertVerificationError, match="expired"):
            _get(srv.port, EXP, NAMES.path("expired"), pki.ca_pem)
        with pytest.raises(ssl.SSLCertVerificationError, match="match|mismatch"):
            _get(srv.port, NAMES.host("wronghost"), NAMES.path("wronghost"), pki.ca_pem)
        with pytest.raises(ssl.SSLCertVerificationError, match="self.signed"):
            _get(srv.port, NAMES.host("untrusted"), NAMES.path("untrusted"), pki.ca_pem)
        with pytest.raises(ssl.SSLError):
            _get(srv.port, "unknown.sheepssl.localhost", "/", pki.ca_pem)
    # Teardown joins the listener, but clients may finish before the connection
    # workers record their receipts. Wait for all seven workers before reading.
    for _ in range(7):
        completed.get(timeout=5)
    rows = srv.rows()
    reqs = sx.fixture_requests(rows, OK, NAMES.path("ok"))
    assert len(reqs) == 1 and reqs[0]["response_sent"] and reqs[0]["status"] == 200
    assert not sx.fixture_requests(rows, EXP)  # refused handshakes never reach HTTP
    assert sum(row["event"] == "tls-failed" for row in rows) == 4
    assert [json.loads(line) for line in receipts.read_text().splitlines()] == rows


def test_fixture_refuses_non_loopback_peers_before_tls(pki):
    with fx.TlsFixture(NAMES, pki, port=0, addresses=("127.0.0.1",), peer_allowed=lambda _a: False) as srv:
        with pytest.raises((ssl.SSLError, OSError)):
            _get(srv.port, OK, NAMES.path("ok"), pki.ca_pem)
        rows = srv.rows()
    assert [r["event"] for r in rows] == ["refused-peer"]


def test_fixture_bind_failure_is_unavailable(pki):
    with fx.TlsFixture(NAMES, pki, port=0, addresses=("127.0.0.1",)) as srv:
        with pytest.raises(fx.FixtureUnavailable):
            fx.TlsFixture(NAMES, pki, port=srv.port, addresses=("127.0.0.1",))


def test_plain_fixture():
    from urllib.request import urlopen
    with fx.PlainFixture(NAMES) as plain:
        with urlopen(f"http://127.0.0.1:{plain.port}{plain.path}", timeout=5) as resp:
            assert resp.status == 200 and NAMES.title("plain").encode() in resp.read()
    # Teardown joins the worker that records the response receipt.
    rows = plain.rows()
    assert rows[0]["path"] == NAMES.path("plain") and rows[0]["response_sent"]


def test_find_openssl_refuses_libressl(monkeypatch, tmp_path):
    fake = tmp_path / "openssl"
    fake.write_text("#!/bin/sh\necho 'LibreSSL 3.3.6'\n")
    fake.chmod(0o755)
    monkeypatch.setenv("NS_SHEEPSSL_E2E_OPENSSL", str(fake))
    with pytest.raises(fx.FixtureUnavailable):
        fx.find_openssl()
    fake.write_text("#!/bin/sh\necho 'OpenSSL 3.3.0 9 Apr 2024'\n")
    with pytest.raises(fx.FixtureUnavailable):
        fx.find_openssl()
    fake.write_text("#!/bin/sh\necho 'OpenSSL 3.5.1 1 Jul 2025'\n")
    assert fx.find_openssl() == str(fake)


# ---------------------------------------------------------------- runner (offline parts)

def test_plan_local_arms_required_public_optional():
    def by_name(plan):
        return {n: (s, r) for n, s, r in plan}
    on = by_name(lane.plan_arms("on", "on"))
    for arm in ("plain-http", "positive", "expired", "wronghost", "untrusted"):
        assert on[arm] == ("local", True)
    for arm in lane.PUBLIC:
        assert on[arm] == ("public", False)
    assert not set(lane.PUBLIC) & set(by_name(lane.plan_arms("on", "off")))
    assert set(by_name(lane.plan_arms("off", "on"))) == {"plain-http", "https-not-bridged"}
    assert lane.trust_label("on") == "local-anchor" and lane.trust_label("off") == "n/a"


def test_user_state_guard(tmp_path):
    before = lane.tree_fingerprint(tmp_path / "absent")
    assert before == {"exists": False}
    assert lane.score_user_state(before, before).status == sx.VERIFIED
    d = tmp_path / "sheepssl"
    d.mkdir()
    (d / "sheepssl-ca.pem").write_text("x")
    assert lane.score_user_state(before, lane.tree_fingerprint(d)).status == sx.FAIL
    snap = lane.tree_fingerprint(d)
    (d / "leaf.key").write_text("y")
    assert lane.score_user_state(snap, lane.tree_fingerprint(d)).status == sx.FAIL
    assert lane.real_sheepssl_dir().parts[-2:] == ("SheepStation", "sheepssl")


class _Rows:
    def __init__(self, rows):
        self._rows = rows

    def rows(self):
        return self._rows


def _ctx(tls_rows, sha=CA_SHA):
    plain = _Rows([{"event": "request", "path": NAMES.path("plain"), "status": 200, "response_sent": True}])
    plain.port, plain.path, plain.title = 50000, NAMES.path("plain"), NAMES.title("plain")
    return {"names": NAMES, "plain": plain, "tls": _Rows(tls_rows), "ca_flow": {"completed": True},
            "ca_sha256": sha}


def test_score_all_requires_anchors_and_scores_local_arms():
    args = SimpleNamespace(bridge="on", browser="navigator")
    text = log(*positive_lines(), *positive_lines(cid=5, host=NAMES.host("untrusted"),
                                                   verdict="trust:rejected(-67843)"))
    plan = lane.plan_arms("on", "off")
    drives = {"plain-http": {"title": NAMES.title("plain")}, "positive": {"title": NAMES.title("ok")},
              "untrusted": {"title": "Netscape: " + sx.ERROR_TITLE_TRUST}}
    arms = {a.name: a for a in lane.score_all(text, _ctx(FIXTURE_OK), plan, drives, args)}
    assert arms["test-anchors"].status == sx.VERIFIED and arms["test-anchors"].required
    assert arms["positive"].status == sx.VERIFIED and arms["untrusted"].status == sx.VERIFIED
    assert arms["plain-http"].status == sx.VERIFIED and arms["ca-install"].status == sx.VERIFIED
    assert arms["expired"].status == sx.UNMEASURED      # not driven in this synthetic log
    # Another run's CA, or no witness: the anchors arm refuses and so does the lane.
    arms = {a.name: a for a in lane.score_all(text, _ctx(FIXTURE_OK, sha="cd" * 32), plan, drives, args)}
    assert arms["test-anchors"].status == sx.UNMEASURED
    # A local expired site that was relayed is a FAIL.
    bad = log(*positive_lines(cid=6, host=EXP))
    arms = {a.name: a for a in lane.score_all(bad, _ctx([]), plan, {}, args)}
    assert arms["expired"].status == sx.FAIL


def test_title_reader_skips_floating_palettes_but_never_a_modal():
    from sse2e import uidump

    def win(i, title, modality, visible=True):
        rect = {"left": 0, "top": 0, "right": 10, "bottom": 10}
        return {"index": i, "title": title, "modality": modality, "visible": visible,
                "contentBounds": rect, "structBounds": rect}
    page = win(2, "Netscape: " + NAMES.title("plain"), "none")
    # Shape measured in live-nav-off2: an untitled modeless palette and an untitled window above the page.
    snap = uidump.Snapshot({"windows": [win(0, "", "modeless"), win(1, "", "none"), page], "frontWindowIndex": 0})
    assert lane.title_of(snap) == "Netscape: " + NAMES.title("plain")
    modal = uidump.Snapshot({"windows": [win(0, "", "modal"), page], "frontWindowIndex": 0})
    assert lane.title_of(modal) == ""                      # an alert covers the page: not the page
    hidden = uidump.Snapshot({"windows": [win(0, "Netscape: x", "none", visible=False), page]})
    assert lane.title_of(hidden) == "Netscape: " + NAMES.title("plain")
    assert lane.title_of(None) is None


def test_runner_pins_the_pref_and_wires_fast_path_receipts():
    src = Path(lane.__file__).read_text()
    assert '"--sheepssl", args.bridge' in src and '"--noclipboard", "true"' in src
    assert '"--host_domain", "localhost"' in src and "NS_SHEEPSSL_DIR" in src
    assert '"NS_SLIRP_ALLOW_HOST_LOOPBACK": "1"' in src
    assert 'env["NS_SHEEPSSL_TEST_ANCHORS"]' in src and "NS_SHEEPSSL_LOG_URLS" not in src.split('"""', 2)[2]
    assert "fast_path.receipts(" in src and lane.VERDICT_TAG == "SHEEPSSL-922-VERDICT:"


def test_runner_slot_launch_includes_test_boot_flag(monkeypatch, tmp_path):
    from sse2e import native_nvram, session
    from sse2e.harness_boot import TEST_BOOT_ARG

    commands = []

    class RefusedRelay:
        stdout = iter(())
        pid = 17

        def poll(self):
            return 2

    monkeypatch.setattr(session, "_shared_boot_admission",
                        lambda allow_exclusive=False: {"mode": "shared", "token": "t", "owner_pid": 1, "purpose": "test"})
    monkeypatch.setattr(session.subprocess, "Popen", lambda cmd, **_kw: commands.append(cmd) or RefusedRelay())
    monkeypatch.setattr(session, "wait_for_lifecycle_lease",
                        lambda *_a, **_kw: (_ for _ in ()).throw(session.LifecycleLeaseNotPublished("stop")))
    runner = lane.SlotRunner(tmp_path / "system.dsk", tmp_path / "ui", 5,
                             profile=lane.PROFILE, extra_env={"NS_SHEEPSSL_DIR": str(tmp_path / "ssl")},
                             emulator_args=("--mousebus", "adb", "--noclipboard", "true",
                                            "--sheepssl", "off", "--host_domain", "localhost"),
                             timeout=lane.BOOT_TIMEOUT_S, slot_exclusive=False,
                             functional_admission=False, native=native_nvram.launch_inputs("off"))
    with pytest.raises(session.LifecycleLeaseNotPublished, match="stop"):
        runner.start()
    cmd = commands[0]
    first_sep = cmd.index("--")
    second_sep = cmd.index("--", first_sep + 1)
    assert cmd[:3] == [str(session.SHEEP), "boot", "--profile"]
    assert TEST_BOOT_ARG in cmd[first_sep + 1:second_sep]
    assert cmd[second_sep + 1:] == ["--mousebus", "adb", "--noclipboard", "true",
                                    "--sheepssl", "off", "--host_domain", "localhost"]


def test_ie_ca_flow_handles_reused_dialog_ptr_and_visit_rules(monkeypatch, tmp_path):
    from sse2e import modal_alert, uidump

    def dlg(items, *, title="Detailed Cookie Alert"):
        rect = {"left": 90, "top": 120, "right": 540, "bottom": 370}
        return uidump.Snapshot({
            "screen": {"width": 640, "height": 480},
            "windows": [{
                "index": 0, "ptr": "0x0eb14160", "title": title, "windowClass": "dialog",
                "modality": "modeless", "isDialog": True, "visible": True, "active": True,
                "contentBounds": rect, "structBounds": rect, "items": items,
            }],
            "frontWindowIndex": 0,
        })

    def btn(idx, text, x=460, enabled=True, hilite=0):
        return {"index": idx, "type": "button", "rect": {"left": x, "top": 336, "right": x + 68, "bottom": 356},
                "enabled": enabled, "hilite": hilite, "text": text, "actionable": enabled and hilite != 255}

    def txt(idx, text):
        return {"index": idx, "type": "staticText", "rect": {"left": 176, "top": 141, "right": 500, "bottom": 180},
                "enabled": False, "text": text}

    def chk(idx, text, checked):
        return {"index": idx, "type": "checkbox", "rect": {"left": 177, "top": 270 + idx * 20, "right": 525, "bottom": 286 + idx * 20},
                "enabled": True, "text": text, "value": 1 if checked else 0}

    none_dlg = uidump.Snapshot({
        "screen": {"width": 640, "height": 480},
        "windows": [{"index": 0, "ptr": "0x0e984480", "title": "about:blank", "windowClass": "document",
                     "modality": "none", "isDialog": False, "visible": True,
                     "contentBounds": {"left": 1, "top": 21, "right": 559, "bottom": 458},
                     "structBounds": {"left": 1, "top": 21, "right": 559, "bottom": 458}, "items": []}],
        "frontWindowIndex": 0,
    })
    pages = [
        dlg([txt(1, "You have been sent a Certificate Authority."), btn(2, "View Certificate Authority")]),
        dlg([txt(1, "The Certificate Authority you received has the following values:"),
             chk(2, "I have verified that the Certificate is not a forgery", False),
             chk(3, "I trust the Issuer to verify Internet security", False),
             btn(4, "Accept", enabled=False, hilite=255), btn(5, "Decline", x=379)]),
        dlg([txt(1, "The Certificate Authority you received has the following values:"),
             chk(2, "I have verified that the Certificate is not a forgery", True),
             chk(3, "I trust the Issuer to verify Internet security", False),
             btn(4, "Accept", enabled=False, hilite=255), btn(5, "Decline", x=379)]),
        dlg([txt(1, "The Certificate Authority you received has the following values:"),
             chk(2, "I have verified that the Certificate is not a forgery", True),
             chk(3, "I trust the Issuer to verify Internet security", True),
             btn(4, "Accept", enabled=True, hilite=0), btn(5, "Decline", x=379)]),
        dlg([txt(1, "Please define a certificate password."), btn(2, "OK")]),
        dlg([txt(1, "Confirm the certificate password by entering it again."), btn(2, "OK")]),
        dlg([txt(1, "Adding a certificate. Please enter your certificate password."), btn(2, "OK")]),
        dlg([txt(1, "The Certificate Authority has been added successfully."), btn(2, "OK")]),
    ]
    stage = {"i": 0}
    clicks = []

    class FakeVnc:
        def held_click(self, x, y, **_kw):
            clicks.append((x, y))
            if stage["i"] < len(pages):
                stage["i"] += 1

    monkeypatch.setattr(lane, "front", lambda _r: pages[stage["i"]] if stage["i"] < len(pages) else none_dlg)
    monkeypatch.setattr(lane.uidump, "sync_guest_geometry", lambda *_a: None)
    monkeypatch.setattr(lane.nf, "capture_evidence", lambda *_a: True)
    monkeypatch.setattr(lane.time, "sleep", lambda _s: None)
    runner = SimpleNamespace(verify=lambda **_kw: None)
    rec = lane.ie_ca_flow(runner, FakeVnc(), tmp_path)
    assert rec["completed"] is True
    assert rec["dismissed"] == [
        "ie-ca-sent",
        "tick:I have verified that the Certificate is not a forgery",
        "tick:I trust the Issuer to verify Internet security",
        "Accept",
        "ie-pass-define",
        "ie-pass-confirm",
        "ie-pass-adding",
        "ie-ca-added",
    ]
    assert len(clicks) == 8

    notice = dlg([txt(1, "You are entering a page which is secure."), btn(2, "OK")], title="Security Notice")
    pw = dlg([txt(1, "Establishing a secure connection. Please enter your certificate password."), btn(2, "OK")],
             title="")
    assert modal_alert.match_known(pw, lane.IE_VISIT_RULES)[0].name == "ie-pass-enter"
    assert modal_alert.match_known(notice, lane.IE_VISIT_RULES)[0].name == "ie-security-notice"
    nav_notice = dlg(
        [
            txt(1, "You have requested a secure document. The document and any information "
                   "you send back are encrypted for privacy while in transit."),
            btn(2, "OK"),
            btn(3, "Don't Show Again", x=300),
        ],
        title="",
    )
    rule, _win, matched_btn = modal_alert.match_known(nav_notice, lane.VISIT_RULES["navigator"])
    assert rule.name == "nav-security-notice"
    assert matched_btn.text == "Don't Show Again"

    inactive_notice = uidump.Snapshot({
        "screen": {"width": 640, "height": 480},
        "modalActive": True,
        "windows": [{
            "index": 0, "ptr": "0x0eb14200", "title": "Security Notice", "windowClass": "dialog",
            "modality": "modal", "isDialog": True, "visible": True, "active": False,
            "contentBounds": {"left": 90, "top": 120, "right": 540, "bottom": 300},
            "structBounds": {"left": 90, "top": 120, "right": 540, "bottom": 300},
            "items": [
                {"index": 1, "type": "staticText",
                 "rect": {"left": 176, "top": 141, "right": 500, "bottom": 180},
                 "enabled": False, "text": "You are entering a page which is secure."},
                {"index": 2, "type": "button",
                 "rect": {"left": 410, "top": 220, "right": 478, "bottom": 240},
                 "enabled": True, "hilite": 0, "text": "OK", "actionable": True},
            ],
        }],
        "frontWindowIndex": 0,
    })
    visit_stage = {"n": 0}
    visit_clicks = []

    class VisitVnc:
        def held_click(self, x, y, **_kw):
            visit_clicks.append((x, y))
            visit_stage["n"] += 1

    monkeypatch.setattr(lane, "front", lambda _r: inactive_notice if visit_stage["n"] == 0 else none_dlg)
    visit_runner = SimpleNamespace(dump_dir=tmp_path, verify=lambda **_kw: None)
    visit_rec = {}
    lane._dismiss_visit_modals(visit_runner, VisitVnc(), lane.VISIT_RULES["ie5"], visit_rec)
    assert visit_rec["dismissed"] == ["ie-security-notice"]
    assert len(visit_clicks) == 1
    assert any("not clickable" in note for note in visit_rec["modal_notes"])


def test_navigator_finder_steps_read_foreground_qualified_snapshots(monkeypatch, tmp_path):
    # #64: the Finder waits run on a foreground-qualified driver carrying the lane's
    # guards; the caller's ordinary driver is not used for them.
    events, built = [], []
    pipeline, ordinary = object(), object()

    def fake_nav_driver(runner, vnc, artifacts, *, guards_pipeline=None):
        transport = lane.nf.finder_snapshot_transport(runner)
        built.append((transport.qualified, guards_pipeline))
        return "qualified-driver"

    monkeypatch.setattr(lane.nf, "finder_navigation_driver", fake_nav_driver)
    monkeypatch.setattr(lane.finder_mod, "close_to_desktop",
                        lambda d, **_kw: events.append(("close", d)))
    monkeypatch.setattr(lane.finder_mod, "open_item",
                        lambda d, c, **kw: events.append(("open", d, c, kw["parent_title"])))

    def dispatch(driver, name, *, parent_title, cursor, **kw):
        assert driver == "qualified-driver"
        assert name == "Netscape Communicator"
        assert parent_title == lane.BROWSERS["navigator"][0][-1]
        return cursor()

    monkeypatch.setattr(lane.finder_mod, "dispatch_open", dispatch)
    cursors = []
    monkeypatch.setattr(lane.waits, "wait_for_app_event", lambda *_a, **kw: cursors.append(kw["cursor"]))
    runner = SimpleNamespace(dump_dir=tmp_path, log_text=lambda: "[APP] stale\n",
                             extra_env={"NS_UI_FOREGROUND_SNAPSHOT": "1"})
    releases = []
    vnc = SimpleNamespace(key_up=releases.append)
    lane._launch_browser(runner, vnc, ordinary, tmp_path, "navigator", pipeline)
    assert cursors == [1] and releases == ["super"]
    assert built == [(True, pipeline)]
    components = lane.BROWSERS["navigator"][0]
    assert events == [("close", "qualified-driver")] + [
        ("open", "qualified-driver", c, "Desktop" if i == 0 else components[i - 1])
        for i, c in enumerate(components)]


def test_navigator_unauthenticated_finder_owner_scores_unmeasured(monkeypatch, tmp_path):
    # #64 review: a qualified identity refusal during navigation is UNMEASURED, not FAIL.
    monkeypatch.setattr(lane.nf, "finder_navigation_driver", lambda *_a, **_kw: "qualified-driver")
    monkeypatch.setattr(lane.finder_mod, "close_to_desktop", lambda *_a, **_kw: None)

    def refused(*_a, **_kw):
        raise lane.nf.CensusUnmeasured("foreground snapshot identity unavailable")

    monkeypatch.setattr(lane.finder_mod, "open_item", refused)
    runner = SimpleNamespace(dump_dir=tmp_path, log_text=lambda: "")
    with pytest.raises(lane.nf.ObservationUnavailable):
        lane._launch_browser(runner, SimpleNamespace(), object(), tmp_path, "navigator", object())
    # The lane's catch-all is what turns that exception into the verdict.
    src = Path(lane.__file__).read_text()
    unmeasured = src.split('"UNMEASURED" if isinstance(exc, (', 1)[1].split(")) else", 1)[0]
    assert "nf.ObservationUnavailable" in unmeasured


# ---------------------------------------------------------------- #47 simplifier arms

SIMPLE = fx.simple_path(NAMES)
SIMPLE_TITLE = "Netscape: " + fx.simple_title(NAMES)


def test_simplify_state_witness_matches_the_pin():
    witnesses = {
        "default": log("[SHEEPSSL] html_simplify=on source=default"),
        "on": log("[SHEEPSSL] html_simplify=on source=env"),
        "off": log("[SHEEPSSL] html_simplify=off source=pref"),
    }
    # Each arm accepts exactly its own witness (#47 slice 4: default on, Off via the pref).
    for expect in witnesses:
        for given, text in witnesses.items():
            want = sx.VERIFIED if given == expect else sx.FAIL
            assert sx.score_simplify_state(sx.parse(text), expect=expect).status == want, (expect, given)
    # The pre-slice-4 default (off) and an inherited NS_SHEEPSSL_SIMPLIFY are not the arm claimed.
    for text in ("[SHEEPSSL] html_simplify=off source=default", "[SHEEPSSL] html_simplify=off source=env"):
        assert sx.score_simplify_state(sx.parse(log(text)), expect="off").status == sx.FAIL
        assert sx.score_simplify_state(sx.parse(log(text)), expect="default").status == sx.FAIL
    # A refused input fails even when on/source match.
    refused = log("[SHEEPSSL] html_simplify=on source=default env=refused")
    assert sx.score_simplify_state(sx.parse(refused), expect="default").status == sx.FAIL
    refused = log("[SHEEPSSL] html_simplify=off source=pref pref=refused")
    assert sx.score_simplify_state(sx.parse(refused), expect="off").status == sx.FAIL
    assert sx.score_simplify_state(sx.parse(log()), expect="default").status == sx.UNMEASURED
    # A per-connection event is not a lifecycle witness.
    conn_only = log(*positive_lines(), "[SHEEPSSL] conn=4 html_simplify=original")
    assert sx.score_simplify_state(sx.parse(conn_only), expect="on").status == sx.UNMEASURED


def _simplified_log(cid=4, event="html_simplify=rewritten framing=length bytes_in=900 bytes_out=700 scripts=1 "
                                 "renamed=5 images=0 images_to_alt=0 entities=12 fallbacks=6 unknown=0 link=1"):
    return positive_lines(cid=cid) + [f"[SHEEPSSL] conn={cid} {event}"]


FIXTURE_SIMPLE = [{"event": "request", "host": OK, "path": SIMPLE, "status": 200, "response_sent": True}]


def test_simplified_arm_needs_a_new_rewritten_conn_with_link():
    def score(text, before=(), title=SIMPLE_TITLE, rows=FIXTURE_SIMPLE):
        return sx.score_simplified(sx.parse(text), host=OK, path=SIMPLE, title=title,
                                   expected_title=fx.simple_title(NAMES), fixture_rows=rows, conns_before=before)
    good = log(*_simplified_log())
    assert score(good).status == sx.VERIFIED
    assert score(good, before=[[1, 4]]).status == sx.UNMEASURED          # an earlier arm's connection
    assert score(log(*positive_lines())).status == sx.FAIL                # relayed, never rewritten
    assert score(log(*_simplified_log(event="html_simplify=skipped reason=charset framing=length bytes=9"))
                 ).status == sx.FAIL
    assert score(log(*_simplified_log(event="html_simplify=rewritten framing=length link=0"))).status == sx.FAIL
    assert score(good, rows=[]).status == sx.FAIL
    assert score(good, title="Netscape: something else").status == sx.UNMEASURED


def test_view_original_arm_needs_the_opt_out_and_no_marker_at_the_site():
    def score(text, before=([1, 4],), rows=FIXTURE_SIMPLE, method="click"):
        return sx.score_view_original(sx.parse(text), host=OK, path=SIMPLE, title=SIMPLE_TITLE,
                                      expected_title=fx.simple_title(NAMES), fixture_rows=rows,
                                      conns_before=before, method=method)
    text = log(*_simplified_log(), *_simplified_log(cid=5, event="html_simplify=original"))
    arm = score(text)
    assert arm.status == sx.VERIFIED and arm.evidence["method"] == "click"
    # No forging: a typed marker URL proves the marker, not the banner link.
    assert score(text, method="typed").status == sx.UNMEASURED
    assert score(text, method="none").status == sx.UNMEASURED
    assert score(log(*_simplified_log(), *_simplified_log(cid=5)), method="typed").status == sx.FAIL
    leaked = FIXTURE_SIMPLE + [{"event": "request", "host": OK, "path": SIMPLE + "?sheepstation-original=1",
                                "status": 404, "response_sent": True}]
    assert score(text, rows=leaked).status == sx.FAIL
    assert score(log(*_simplified_log(), *_simplified_log(cid=5))).status == sx.FAIL     # simplified anyway
    both = log(*_simplified_log(), *_simplified_log(cid=5, event="html_simplify=original"),
               "[SHEEPSSL] conn=5 html_simplify=rewritten framing=length link=1")
    assert score(both).status == sx.FAIL
    assert score(log(*_simplified_log())).status == sx.UNMEASURED                       # no new conn


def test_plan_and_args_for_simplify():
    for simplify in ("default", "on"):
        plan = {n: (s, r) for n, s, r in lane.plan_arms("on", "off", simplify)}
        assert plan["simplified"] == ("local", True) and plan["view-original"] == ("local", True)
        assert "unsimplified" not in plan
    # The product default is on (#47 slice 4), so a plain bridge-on run checks the simplifier.
    assert "simplified" in {n for n, _s, _r in lane.plan_arms("on", "off")}
    off = {n: (s, r) for n, s, r in lane.plan_arms("on", "off", "off")}
    assert off["unsimplified"] == ("local", True)
    assert "simplified" not in off and "view-original" not in off
    assert set(n for n, _s, _r in lane.plan_arms("off", "off", "default")) == {"plain-http", "https-not-bridged"}
    for simplify in ("on", "off"):
        with pytest.raises(SystemExit):
            lane.main(["--bridge", "off", "--simplify", simplify, "--plan"])
    assert lane.main(["--bridge", "off", "--plan"]) == 0
    assert lane.build_parser().parse_args([]).simplify == "default"


def test_unsimplified_arm_needs_a_new_conn_with_no_simplifier_event():
    def score(text, before=(), title=SIMPLE_TITLE, rows=FIXTURE_SIMPLE):
        return sx.score_unsimplified(sx.parse(text), host=OK, path=SIMPLE, title=title,
                                     expected_title=fx.simple_title(NAMES), fixture_rows=rows, conns_before=before)
    plain = log(*positive_lines())
    assert score(plain).status == sx.VERIFIED
    assert score(plain, before=[[1, 4]]).status == sx.UNMEASURED            # no new connection
    for event in ("html_simplify=rewritten framing=length link=1", "html_simplify=original",
                  "html_simplify=skipped reason=charset framing=length bytes=9"):
        assert score(log(*_simplified_log(event=event))).status == sx.FAIL, event
    assert score(plain, rows=[]).status == sx.FAIL
    assert score(plain, title="Netscape: something else").status == sx.UNMEASURED


def test_simplify_fixture_page_is_served_as_utf8(pki):
    with fx.TlsFixture(NAMES, pki, port=0, addresses=("127.0.0.1",)) as srv:
        reply = _get(srv.port, OK, SIMPLE + "?x=1", pki.ca_pem)
    head, _, body = reply.partition(b"\r\n\r\n")
    assert head.startswith(b"HTTP/1.0 200") and b"Content-Type: text/html; charset=utf-8" in head
    assert body == fx.simple_page(NAMES)
    text = body.decode("utf-8")
    assert fx.simple_title(NAMES) in text and "&middot;" in text and "é" in text and "<script>" in text
    assert "<a " not in text.lower()  # find_link relies on the banner being the only link


def test_find_link_reads_blue_text_on_the_banner_only():
    from PIL import Image as PILImage
    img = PILImage.new("RGB", (200, 150), (221, 221, 221))
    for x in range(10, 30):                       # a blue toolbar icon on Platinum grey
        for y in range(5, 15):
            img.putpixel((x, y), (0, 0, 255))
    for x in range(5, 195):                       # the yellow page
        for y in range(40, 145):
            img.putpixel((x, y), (255, 255, 0))
    for x in range(150, 190):                     # a floating palette over the page, blue icon
        for y in range(40, 100):
            img.putpixel((x, y), (221, 221, 221) if not (160 <= x < 170 and y < 60) else (0, 0, 255))
    for x in range(20, 150):                      # the banner row (#e8e8e8)
        for y in range(45, 60):
            img.putpixel((x, y), (232, 232, 232))
    for x in range(100, 140):                     # "View original"
        for y in range(48, 56):
            img.putpixel((x, y), (0, 0, 238))
    assert lane.find_link(img, (0, 0, 200, 150)) == (119, 51)
    assert lane.find_link(img, (0, 0, 200, 30)) is None       # no banner row in the box
    plain = PILImage.new("RGB", (50, 50), (255, 255, 0))
    assert lane.find_link(plain, (0, 0, 50, 50)) is None


# ---------------------------------------------------------------- #47 slice 5: images arm

IMAGES = fx.images_path(NAMES)
IMAGES_TITLE = "Netscape: " + fx.images_title(NAMES)


def _images_log(cid=6, page_event=None, image_events=None):
    page_event = page_event or ("html_simplify=rewritten framing=length bytes_in=400 bytes_out=500 scripts=0 "
                                "renamed=0 images=0 images_to_alt=0 entities=0 fallbacks=0 unknown=0 link=1")
    image_events = image_events if image_events is not None else [
        "image_convert=rewritten framing=length bytes_in=90 bytes_out=1200 from=webp to=jpeg in=160x120 "
        "out=160x120 frames=1",
        "image_convert=rewritten framing=length bytes_in=80 bytes_out=1100 from=webp to=jpeg in=200x100 "
        "out=200x100 frames=1",
        "image_convert=rewritten framing=length bytes_in=70 bytes_out=900 from=webp to=png in=120x80 "
        "out=120x80 frames=1",
    ]
    return positive_lines(cid=cid) + [f"[SHEEPSSL] conn={cid} {e}" for e in [page_event, *image_events]]


FIXTURE_IMAGES = [{"event": "request", "host": OK, "path": IMAGES, "status": 200, "response_sent": True}] + [
    {"event": "request", "host": OK, "path": f"{SEG}/img/{n}", "status": 200, "response_sent": True}
    for n in fx.IMAGES]
DRAWN = {"a.webp": 160 * 120, "b": 200 * 100, "c.webp": 0}


def test_images_arm_needs_conversion_and_drawn_pixels():
    def score(text, before=(), title=IMAGES_TITLE, rows=FIXTURE_IMAGES, pixels=DRAWN, scale=1.0):
        return sx.score_images(sx.parse(text), host=OK, path=IMAGES, title=title,
                               expected_title=fx.images_title(NAMES), fixture_rows=rows, conns_before=before,
                               pixels=pixels, images=lane.images_expectation(scale))
    good = log(*_images_log())
    arm = score(good)
    assert arm.status == sx.VERIFIED and "c.webp:converted/0px" in arm.reason   # PNG alpha: reported only
    assert score(good, before=[[1, 6]]).status == sx.UNMEASURED                  # an earlier arm's conn
    assert score(log(*_images_log(image_events=[]))).status == sx.FAIL           # relayed as WebP
    one = _images_log(image_events=["image_convert=rewritten framing=length from=webp to=jpeg in=160x120 out=1x1",
                                    "image_convert=skipped reason=truncated framing=length bytes=80"])
    assert score(log(*one)).status == sx.FAIL                                    # b not converted
    alt = ("html_simplify=rewritten framing=length scripts=0 renamed=0 images=0 images_to_alt=2 entities=0 "
           "fallbacks=0 unknown=0 link=1")
    assert score(log(*_images_log(page_event=alt))).status == sx.FAIL           # alt text, not images
    assert score(log(*_images_log(page_event="html_simplify=skipped reason=charset"))).status == sx.FAIL
    assert score(good, pixels={"a.webp": 160 * 120, "b": 10, "c.webp": 0}).status == sx.FAIL   # not drawn
    assert score(good, pixels={"a.webp": 160 * 120, "b": 200 * 100}, scale=2.0).status == sx.FAIL
    assert score(good, pixels={"a.webp": 4 * 160 * 120, "b": 4 * 200 * 100}, scale=2.0).status == sx.VERIFIED
    assert score(good, pixels=None).status == sx.UNMEASURED
    assert score(good, rows=FIXTURE_IMAGES[:1]).status == sx.FAIL
    assert score(good, title="Netscape: other").status == sx.UNMEASURED


def test_images_arm_planned_with_the_simplifier_only():
    for simplify in ("on", "default"):
        names = [n for n, _s, _r in lane.plan_arms("on", "off", simplify)]
        assert ("images", "local", True) in lane.plan_arms("on", "off", simplify)
        # view-original stays the last arm on the ok host (its scoring window has no end)
        assert names.index("images") < names.index("simplified") < names.index("view-original")
    assert "images" not in {n for n, _s, _r in lane.plan_arms("on", "off", "off")}
    assert "images" not in {n for n, _s, _r in lane.plan_arms("off", "off", "on")}
    want = lane.images_expectation(1.0)
    assert want["a.webp"] == {"in": "160x120", "to": "jpeg", "expected_px": 19200, "required": True}
    assert want["c.webp"]["to"] == "png" and not want["c.webp"]["required"]


def test_images_fixture_serves_webp_pages_and_images(pki):
    from io import BytesIO

    from PIL import Image as PILImage
    with fx.TlsFixture(NAMES, pki, port=0, addresses=("127.0.0.1",)) as srv:
        page = _get(srv.port, OK, IMAGES, pki.ca_pem)
        imgs = {n: _get(srv.port, OK, f"{SEG}/img/{n}", pki.ca_pem) for n in fx.IMAGES}
        other = _get(srv.port, OK, f"{SEG}/img/zz.webp", pki.ca_pem)
    head, _, body = page.partition(b"\r\n\r\n")
    assert head.startswith(b"HTTP/1.0 200") and body == fx.images_page(NAMES)
    text = body.decode("ascii")
    assert f'src="{SEG}/img/a.webp"' in text and f'src="{SEG}/img/b"' in text and ".jpg" not in text
    for n, reply in imgs.items():
        head, _, body = reply.partition(b"\r\n\r\n")
        assert head.startswith(b"HTTP/1.0 200") and b"Content-Type: image/webp" in head
        (w, h), colour, alpha = fx.IMAGES[n]
        with PILImage.open(BytesIO(body)) as im:
            assert im.format == "WEBP" and im.size == (w, h)
            assert im.convert("RGBA").getpixel((w - 1, h - 1)) == colour + (255,)
            assert im.convert("RGBA").getpixel((0, 0))[3] == (0 if alpha else 255)
    assert other.startswith(b"HTTP/1.0 404")


def test_count_image_pixels(tmp_path):
    from PIL import Image as PILImage
    img = PILImage.new("RGB", (100, 50), (255, 255, 255))
    for x in range(10):
        for y in range(10):
            img.putpixel((x, y), (250, 20, 245))      # magenta after JPEG
            img.putpixel((x + 20, y), (10, 240, 250))  # cyan
            img.putpixel((x + 40, y), (5, 150, 10))    # green
            img.putpixel((x + 60, y), (128, 128, 128))  # neither
    img.save(tmp_path / "w.png")
    assert lane.count_image_pixels(tmp_path / "w.png") == {"a.webp": 100, "b": 100, "c.webp": 100}


def test_arm_windows_are_bounded_so_arm_order_is_free():
    # View original (conn 5), then the images page rewritten on conn 6: same host, same token
    # segment. With the window's end recorded, conn 6 belongs to the later arm.
    text = log(*_simplified_log(), *_simplified_log(cid=5, event="html_simplify=original"), *_images_log(cid=6))

    def view(after):
        return sx.score_view_original(sx.parse(text), host=OK, path=SIMPLE, title=SIMPLE_TITLE,
                                      expected_title=fx.simple_title(NAMES), fixture_rows=FIXTURE_SIMPLE,
                                      conns_before=[[1, 4]], conns_after=after, method="click")
    assert view([[1, 4], [1, 5]]).status == sx.VERIFIED
    assert view(None).status == sx.FAIL                     # open-ended: conn 6 misread as this arm's
    assert view([[1, 4]]).status == sx.UNMEASURED           # no connection inside the window
    # The images arm before both: its window ends before the simplifier arms' connections.
    images_first = log(*_images_log(cid=4), *_simplified_log(cid=5, event="html_simplify=rewritten framing=length "
                                                             "scripts=0 renamed=0 images=0 images_to_alt=3 link=1"))
    arm = sx.score_images(sx.parse(images_first), host=OK, path=IMAGES, title=IMAGES_TITLE,
                          expected_title=fx.images_title(NAMES), fixture_rows=FIXTURE_IMAGES, conns_before=[],
                          conns_after=[[1, 4]], pixels=DRAWN, images=lane.images_expectation(1.0))
    assert arm.status == sx.VERIFIED and arm.evidence["conns"] == [4]
    # A late event on a connection inside the window still counts (the bound is on connections).
    late = sx._new_conns_for(sx.parse(text), OK, SEG, before=[], after=[[1, 5]])
    assert [c.id for c in late] == [5]


def test_positive_and_trust_scorers_are_bounded_to_arm_window():
    # #82: `positive` and the `images`/`simplified` arms all share (OK, SEG). Without a
    # connection window, `score_positive` picked `matches[-1]`, misattributing a later arm's
    # connection (e.g. conn 6 from `images`) to `positive` even when `positive` itself never
    # completed (or failed handshake in conn 2).
    bad_pos_attach = [
        f"[SHEEPSSL] conn=2 attach route=tls dst=127.0.0.1:443 names={OK} live=1",
        f"[SHEEPSSL] conn=2 outcome=local-handshake-failed ssl_error=unknown_ca",
    ]
    text = log(*bad_pos_attach, *_images_log(cid=6))
    # Proof of the #82 bug when unbounded: conn 6 from `images` gets misattributed to `positive`.
    unbounded = sx.score_positive(
        sx.parse(text),
        name="positive",
        host=OK,
        path=NAMES.path("ok"),
        expected_title=NAMES.title("ok"),
        title=NAMES.title("ok"),
        fixture_rows=FIXTURE_OK,
    )
    assert unbounded.evidence.get("conn") == 6

    arm = sx.score_positive(
        sx.parse(text),
        name="positive",
        host=OK,
        path=NAMES.path("ok"),
        expected_title=NAMES.title("ok"),
        title=NAMES.title("ok"),
        fixture_rows=FIXTURE_OK,
        conns_before=[],
        conns_after=[[1, 2]],
    )
    assert arm.status == sx.FAIL
    assert "local handshake failed" in arm.reason
    assert arm.evidence.get("conn") is None
    assert arm.evidence.get("attached_conns") == [2]

    # Empty window (nothing attached for `positive` before conn 6 ran): must be UNMEASURED,
    # never misattributed to conn 6.
    arm_empty = sx.score_positive(
        sx.parse(text),
        name="positive",
        host=OK,
        path=NAMES.path("ok"),
        expected_title=NAMES.title("ok"),
        title=NAMES.title("ok"),
        fixture_rows=FIXTURE_OK,
        conns_before=[[1, 1]],
        conns_after=[[1, 1]],
    )
    assert arm_empty.status == sx.UNMEASURED

    # Trust failure scorer is also bounded to its own arm's window while keeping the global
    # security check (verified/relayed anywhere for untrusted host -> FAIL).
    trust_text = log(*positive_lines(cid=7, host=EXP, verdict="trust:expired"))
    bounded_trust = sx.score_trust_failure(
        sx.parse(trust_text),
        name="expired",
        host=EXP,
        path=NAMES.path("expired"),
        expected_reason="trust:expired",
        title=sx.ERROR_TITLE_TRUST,
        fixture_rows=(),
        conns_before=[],
        conns_after=[[1, 5]],
    )
    assert bounded_trust.status == sx.UNMEASURED

    # `score_all` forwards each arm's `conns_before`/`conns_after` window to `score_positive`
    # and `score_trust_failure` (and `_execute_arms` records `conns_before` for every arm).
    ev_log = log(*positive_lines(cid=2, host=OK), *_images_log(cid=6))
    ctx = {"names": NAMES, "tls": type("T", (), {"rows": lambda self: FIXTURE_OK})(),
           "ca_sha256": None, "ca_flow": {}}
    args = type("A", (), {"bridge": "on", "simplify": "default", "browser": "ie5"})()
    plan = [("positive", "local", True)]
    drives = {"positive": {"title": NAMES.title("ok"), "conns_before": [[1, 1]], "conns_after": [[1, 2]]}}
    scored = lane.score_all(ev_log, ctx, plan, drives, args)
    pos_arm = [a for a in scored if a.name == "positive"][0]
    assert pos_arm.status == sx.VERIFIED
    assert pos_arm.evidence["conn"] == 2
