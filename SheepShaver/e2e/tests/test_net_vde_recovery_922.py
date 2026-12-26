"""Offline unit, contract, and negative-control / mutant-kill tests for
private-VDE TCP echo link-loss recovery and multicast restart contracts (#205).
"""
from __future__ import annotations

from pathlib import Path
import runpy
import struct
import sys

import pytest

import run_net_vde_recovery_922 as lane

PEER_PATH = Path(__file__).resolve().parents[2] / "tools" / "ether-ndrv" / "vde_ip_peer.py"
ETHER_UNIX_PATH = Path(__file__).resolve().parents[2] / "src" / "Unix" / "ether_unix.cpp"
sys.path.insert(0, str(PEER_PATH.parent))
import vde_ip_peer as peer  # noqa: E402


# ---- 1. Private VDE ARP/DHCP/TCP/Multicast peer engine contracts ----

def _parse_ipv4(frame: bytes):
    assert len(frame) >= 60
    ethertype = struct.unpack("!H", frame[12:14])[0]
    assert ethertype == peer.ETH_IPV4
    ihl = (frame[14] & 0x0F) * 4
    total_len = struct.unpack("!H", frame[16:18])[0]
    proto = frame[23]
    src_ip = frame[26:30]
    dst_ip = frame[30:34]
    return frame[0:6], frame[6:12], proto, src_ip, dst_ip, frame[14 + ihl : 14 + total_len]


def test_vde_ip_peer_dhcp_and_arp_handshakes():
    eng = peer.VdeIpEngine()
    # Build DHCP DISCOVER from guest MAC.
    xid = b"\x11\x22\x33\x44"
    bootp = (
        struct.pack("!BBBB", 1, 1, 6, 0)
        + xid
        + struct.pack("!HH", 0, 0x8000)
        + b"\x00" * 16
        + peer.GUEST_MAC + b"\x00" * 10
        + b"\x00" * 192
        + peer.DHCP_MAGIC
        + bytes([53, 1, 1, 255])
    )
    discover = peer.build_udp_frame(
        peer.BCAST_MAC, peer.GUEST_MAC, b"\x00\x00\x00\x00", b"\xff\xff\xff\xff", 68, 67, bootp,
    )
    replies, events = eng.handle_frame(discover)
    assert len(replies) == 1 and events[0]["event"] == "dhcp-offer"
    assert events[0]["guest_ip"] == "10.99.0.2"

    # DHCP REQUEST -> DHCP ACK.
    req_bootp = bootp[:-4] + bytes([53, 1, 3, 255])
    request = peer.build_udp_frame(
        peer.BCAST_MAC, peer.GUEST_MAC, b"\x00\x00\x00\x00", b"\xff\xff\xff\xff", 68, 67, req_bootp,
    )
    replies, events = eng.handle_frame(request)
    assert len(replies) == 1 and events[0]["event"] == "dhcp-ack"

    # ARP request for 10.99.0.1 -> reply with PEER_MAC; wrong IP -> ignored.
    arp_req = peer.pad_eth(
        peer.BCAST_MAC + peer.GUEST_MAC + struct.pack("!H", peer.ETH_ARP)
        + struct.pack("!HHBBH", 1, peer.ETH_IPV4, 6, 4, 1)
        + peer.GUEST_MAC + peer.ipv4_bytes("10.99.0.2")
        + b"\x00" * 6 + peer.ipv4_bytes("10.99.0.1")
    )
    replies, events = eng.handle_frame(arp_req)
    assert len(replies) == 1 and events[0]["event"] == "arp-reply"
    assert replies[0][22:28] == peer.PEER_MAC

    # Negative control: ARP for another IP gets zero replies.
    arp_other = arp_req[:38] + peer.ipv4_bytes("10.99.0.99") + arp_req[42:]
    assert eng.handle_frame(arp_other) == ([], [])


def test_vde_ip_peer_tcp_single_completion_and_retransmit_suppression():
    eng = peer.VdeIpEngine(tcp_port=7777)
    guest_ip = peer.ipv4_bytes("10.99.0.2")
    peer_ip = peer.ipv4_bytes("10.99.0.1")

    # Negative control: SYN to wrong port (post-loss 7778 on pre-loss peer) gets RST|ACK.
    wrong_syn = peer.build_tcp_frame(
        peer.PEER_MAC, peer.GUEST_MAC, guest_ip, peer_ip, 49152, 7778, 1000, 0, peer.TCP_SYN,
    )
    replies, events = eng.handle_frame(wrong_syn)
    assert len(replies) == 1 and events[0]["event"] == "tcp-rst-other-port"
    _, _, proto, _, _, tcp_body = _parse_ipv4(replies[0])
    assert proto == peer.IP_PROTO_TCP and (tcp_body[13] & (peer.TCP_RST | peer.TCP_ACK)) == (peer.TCP_RST | peer.TCP_ACK)

    # Normal SYN -> SYN-ACK on 7777.
    syn = peer.build_tcp_frame(
        peer.PEER_MAC, peer.GUEST_MAC, guest_ip, peer_ip, 49152, 7777, 1000, 0, peer.TCP_SYN,
    )
    replies, events = eng.handle_frame(syn)
    assert len(replies) == 1 and events[0]["event"] == "tcp-connect"
    _, _, _, _, _, sa = _parse_ipv4(replies[0])
    peer_isn = struct.unpack("!I", sa[4:8])[0]
    assert struct.unpack("!I", sa[8:12])[0] == 1001

    # Payload -> single echo + FIN|ACK.
    payload = b"SYNC:PRE_SYNC:deadbeef0011\n"
    data = peer.build_tcp_frame(
        peer.PEER_MAC, peer.GUEST_MAC, guest_ip, peer_ip, 49152, 7777,
        1001, peer_isn + 1, peer.TCP_PSH | peer.TCP_ACK, payload,
    )
    replies, events = eng.handle_frame(data)
    assert len(replies) == 1 and len(events) == 1
    assert events[0]["event"] == "tcp-echo" and events[0]["completions"] == 1
    assert events[0]["payload"] == "SYNC:PRE_SYNC:deadbeef0011"
    _, _, _, _, _, echo_seg = _parse_ipv4(replies[0])
    assert echo_seg[20:] == payload
    assert (echo_seg[13] & (peer.TCP_PSH | peer.TCP_ACK | peer.TCP_FIN)) == (peer.TCP_PSH | peer.TCP_ACK | peer.TCP_FIN)

    # Mutant / duplicate retransmit control: replaying the exact same segment must
    # NOT emit a second echo or increment completions.
    replies2, events2 = eng.handle_frame(data)
    assert len(replies2) == 1 and events2 == []
    _, _, _, _, _, dup_ack = _parse_ipv4(replies2[0])
    assert dup_ack[20:] == b""
    assert len(eng.echo_events) == 1


def test_vde_ip_peer_multicast_join_and_leave_frames():
    eng = peer.VdeIpEngine(tcp_port=None)
    guest_ip = peer.ipv4_bytes("10.99.0.2")
    peer_ip = peer.ipv4_bytes("10.99.0.1")

    join_req = peer.build_udp_frame(
        peer.PEER_MAC, peer.GUEST_MAC, guest_ip, peer_ip, 7780, 7779,
        b"JOIN:0:224.0.1.77:aaaa1111:224.0.1.78:bbbb2222\n",
    )
    replies, events = eng.handle_frame(join_req)
    assert len(replies) == 4 and events[0]["event"] == "mcast-join-served"
    # First two are stale group 224.0.1.78 -> 01:00:5e:00:01:4e, next two active 224.0.1.77 -> 01:00:5e:00:01:4d.
    assert replies[0][0:6] == bytes.fromhex("01005e00014e")
    assert replies[2][0:6] == bytes.fromhex("01005e00014d")

    leave_req = peer.build_udp_frame(
        peer.PEER_MAC, peer.GUEST_MAC, guest_ip, peer_ip, 7780, 7779,
        b"LEAVE:0:224.0.1.77:cccc3333:dddd4444\n",
    )
    replies, events = eng.handle_frame(leave_req)
    assert len(replies) == 4 and events[0]["event"] == "mcast-leave-served"
    # First three are multicast to left group; final frame is unicast liveness fence.
    assert all(r[0:6] == bytes.fromhex("01005e00014d") for r in replies[:3])
    assert replies[3][0:6] == peer.GUEST_MAC


# ---- 2. TCP link-loss recovery journal & negative controls / mutant kills ----

NONCES_TCP = {
    "PRE_SYNC": "aa11bb22cc33dd44ee55ff66",
    "PRE_ASYNC": "11223344556677889900aabb",
    "POST_SYNC": "ccdd00112233445566778899",
    "POST_ASYNC": "ffeeddccbbaa998877665544",
}

GOOD_TCP_JOURNAL = (
    "BEGIN probe=OtNetRecoveryProbe mode=tcp-recovery gen=0\n"
    "OT_API ready conns=3 using_ctx=1\n"
    "IFACE ip=10.99.0.2 mask=255.255.255.0 gw=10.99.0.1 mtu=1500 mac=52:54:00:12:34:56\n"
    f"PASS PRE_SYNC mode=sync nonce={NONCES_TCP['PRE_SYNC']} bytes=38 completions=1 retries=0\n"
    f"PASS PRE_ASYNC mode=async nonce={NONCES_TCP['PRE_ASYNC']} bytes=40 completions=1 notifier_entries=4 notifier_returns=4 first_event=0x10000001 connect_events=1 data_events=1 ordrel_events=1\n"
    f"PASS POST_SYNC mode=sync nonce={NONCES_TCP['POST_SYNC']} bytes=39 completions=1 retries=4\n"
    f"PASS POST_ASYNC mode=async nonce={NONCES_TCP['POST_ASYNC']} bytes=41 completions=1 notifier_entries=4 notifier_returns=4 first_event=0x10000001 connect_events=1 data_events=1 ordrel_events=1\n"
    "OUTAGE retries=4 ticks=180\n"
    "SUMMARY mode=tcp-recovery passed=4 failed=0\n"
)

GOOD_TCP_LOG = (
    "[GMAC] registered: BAR0 0x80000000+0x200000 PCI 00:0d.0 106b:0021 INTA->OpenPIC 0x29 mac=52:54:00:12:34:56 host-bridge=attached (backend in [GMAC-NET]) [NS_NW_GMAC]\n"
    "VDE-NET state=connected initial=1\n"
    "VDE-NET state=retrying attempt=1 delay_ms=250 cause=gmac-receive errno=0\n"
    "VDE-NET state=connected recovered_after_attempt=2\n"
    "[GMAC-NET] backend=vde attached=1 tx={offered=16 sent=16 q-full=0} rx={host=18 delivered=18}\n"
    f"{lane.POWERDOWN}\n"
    "VDE-NET state=stopped opens=2 closes=2 live=0\n"
)

PRE_EVENTS = [
    {"event": "tcp-echo", "port": 7777, "payload": f"SYNC:PRE_SYNC:{NONCES_TCP['PRE_SYNC']}", "completions": 1},
    {"event": "tcp-echo", "port": 7777, "payload": f"ASYNC:PRE_ASYNC:{NONCES_TCP['PRE_ASYNC']}", "completions": 1},
]
POST_EVENTS = [
    {"event": "tcp-echo", "port": 7778, "payload": f"SYNC:POST_SYNC:{NONCES_TCP['POST_SYNC']}", "completions": 1},
    {"event": "tcp-echo", "port": 7778, "payload": f"ASYNC:POST_ASYNC:{NONCES_TCP['POST_ASYNC']}", "completions": 1},
]


def test_tcp_recovery_scorer_accepts_clean_run_and_kills_mutants():
    res = lane.score_tcp_recovery_journal(
        GOOD_TCP_JOURNAL, NONCES_TCP, PRE_EVENTS, POST_EVENTS, GOOD_TCP_LOG,
    )
    assert res["vde_reconnected"] is True and res["reboot_count"] == 0
    assert res["driver"]["hle_ether_dlpi_calls"] == 0

    # Mutant kills on guest journal:
    for bad_old, bad_new in (
        (NONCES_TCP["POST_ASYNC"], "0" * 24),
        ("completions=1", "completions=2"),
        ("notifier_entries=4 notifier_returns=4", "notifier_entries=0 notifier_returns=0"),
        ("notifier_entries=4 notifier_returns=4", "notifier_entries=4 notifier_returns=3"),
        ("connect_events=1", "connect_events=0"),
        ("data_events=1", "data_events=0"),
        ("mode=async", "mode=sync"),
        ("SUMMARY mode=tcp-recovery passed=4 failed=0", "SUMMARY mode=tcp-recovery passed=3 failed=1"),
    ):
        with pytest.raises(RuntimeError):
            lane.score_tcp_recovery_journal(
                GOOD_TCP_JOURNAL.replace(bad_old, bad_new, 1),
                NONCES_TCP, PRE_EVENTS, POST_EVENTS, GOOD_TCP_LOG,
            )

    # Mutant kills on boot.log (reboot during no-reboot test, missing VDE reconnect, wrong driver, HLE DLPI leak):
    for bad_log in (
        GOOD_TCP_LOG + f"{lane.RESET}\n",
        GOOD_TCP_LOG.replace("VDE-NET state=connected recovered_after_attempt=2\n", ""),
        GOOD_TCP_LOG.replace("opens=2 closes=2", "opens=2 closes=1"),
        GOOD_TCP_LOG + "[ETHER-DLPI] ticks=10 op=init result=1\n",
        GOOD_TCP_LOG + "[ETHER-NDRV] published ot-driver\n",
        GOOD_TCP_LOG.replace("host-bridge=attached", "host-bridge=ot-trial"),
    ):
        with pytest.raises(RuntimeError):
            lane.score_tcp_recovery_journal(
                GOOD_TCP_JOURNAL, NONCES_TCP, PRE_EVENTS, POST_EVENTS, bad_log,
            )

    # Custody mutant kill: missing/duplicated peer receipt.
    with pytest.raises(lane.CustodyError):
        lane.score_tcp_recovery_journal(
            GOOD_TCP_JOURNAL, NONCES_TCP, PRE_EVENTS, [POST_EVENTS[0]], GOOD_TCP_LOG,
        )


# ---- 3. Multicast restart journal & negative controls / mutant kills ----

NONCES_MC = {
    "g0_join": "a00011112222333344445555",
    "g0_left": "a11111112222333344445555",
    "g0_fence": "a22211112222333344445555",
    "g0_stale": "a33311112222333344445555",
    "g1_join": "b00011112222333344445555",
    "g1_left": "b11111112222333344445555",
    "g1_fence": "b22211112222333344445555",
    "g1_stale": "b33311112222333344445555",
}

GOOD_MC_G0 = (
    "BEGIN probe=OtNetRecoveryProbe mode=multicast-restart gen=0\n"
    f"PASS MCAST_JOIN gen=0 group=224.0.1.77 nonce={NONCES_MC['g0_join']} join_rx=1 stale_rx=0\n"
    f"PASS MCAST_LEAVE gen=0 group=224.0.1.77 fence={NONCES_MC['g0_fence']} left_rx=0 fence_rx=1 stale_rx=0\n"
    "SUMMARY mode=multicast-restart gen=0 passed=2 failed=0\n"
)

GOOD_MC_G1 = (
    "BEGIN probe=OtNetRecoveryProbe mode=multicast-restart gen=1\n"
    f"PASS MCAST_JOIN gen=1 group=224.0.1.78 nonce={NONCES_MC['g1_join']} join_rx=1 stale_rx=0\n"
    f"PASS MCAST_LEAVE gen=1 group=224.0.1.78 fence={NONCES_MC['g1_fence']} left_rx=0 fence_rx=1 stale_rx=0\n"
    "SUMMARY mode=multicast-restart gen=1 passed=2 failed=0\n"
)

G0_MC_PEER = [
    {"event": "mcast-join-served", "gen": 0, "nonce": NONCES_MC["g0_join"]},
    {"event": "mcast-leave-served", "gen": 0, "nonce_fence": NONCES_MC["g0_fence"]},
]
G1_MC_PEER = [
    {"event": "mcast-join-served", "gen": 1, "nonce": NONCES_MC["g1_join"]},
    {"event": "mcast-leave-served", "gen": 1, "nonce_fence": NONCES_MC["g1_fence"]},
]

GOOD_MC_LOG_BEFORE = (
    "[GMAC] registered: BAR0 0x80000000+0x200000 PCI 00:0d.0 106b:0021 INTA->OpenPIC 0x29 mac=52:54:00:12:34:56 host-bridge=attached (backend in [GMAC-NET]) [NS_NW_GMAC]\n"
    "VDE-NET state=connected initial=1\n"
    "[GMAC-FRAME] rx n=1 t=1.200 len=60 dst=mcast ip udp 7779>7780\n"
    f"{lane.RESET}\n"
)
GOOD_MC_LOG_AFTER = (
    "[GMAC-NET] backend=vde attached=1 tx={offered=10 sent=10 q-full=0} rx={host=12 delivered=12}\n"
    f"{lane.POWERDOWN}\n"
    "VDE-NET state=stopped opens=2 closes=2 live=0\n"
)


def test_multicast_restart_scorer_accepts_clean_run_and_kills_mutants():
    full_log = GOOD_MC_LOG_BEFORE + GOOD_MC_LOG_AFTER
    offset = len(GOOD_MC_LOG_BEFORE)
    res = lane.score_multicast_restart_journals(
        GOOD_MC_G0, GOOD_MC_G1, NONCES_MC, G0_MC_PEER, G1_MC_PEER, full_log, offset,
    )
    assert res["restart_reset_observed"] is True and res["stale_callbacks"] == 0

    # Mutant kill: stale Gen-0 multicast leaked into Gen 1 (`stale_rx=1`).
    with pytest.raises(RuntimeError):
        lane.score_multicast_restart_journals(
            GOOD_MC_G0, GOOD_MC_G1.replace("stale_rx=0", "stale_rx=1", 1),
            NONCES_MC, G0_MC_PEER, G1_MC_PEER, full_log, offset,
        )

    # Mutant kill: post-leave multicast still delivered (`left_rx=1`).
    with pytest.raises(RuntimeError):
        lane.score_multicast_restart_journals(
            GOOD_MC_G0.replace("left_rx=0", "left_rx=1"), GOOD_MC_G1,
            NONCES_MC, G0_MC_PEER, G1_MC_PEER, full_log, offset,
        )

    # Mutant kill: unicast liveness fence never arrived (`fence_rx=0`).
    with pytest.raises(RuntimeError):
        lane.score_multicast_restart_journals(
            GOOD_MC_G0, GOOD_MC_G1.replace("fence_rx=1", "fence_rx=0"),
            NONCES_MC, G0_MC_PEER, G1_MC_PEER, full_log, offset,
        )

    # Mutant kill: missing authentic Cuda RESET before restart_offset.
    with pytest.raises(RuntimeError):
        lane.score_multicast_restart_journals(
            GOOD_MC_G0, GOOD_MC_G1, NONCES_MC, G0_MC_PEER, G1_MC_PEER,
            full_log.replace(lane.RESET, "NO_RESET"), offset,
        )


# ---- 4. Source contract: reconnectable local VDE socket vs URL restart-required ----

def test_ether_unix_distinguishes_reconnectable_local_vde_from_url_plugins():
    src = ETHER_UNIX_PATH.read_text(encoding="utf-8")
    assert 'strstr(vde_sock, "://") == NULL' in src
    assert "VDE-NET state=failed reason=url-restart-required" in src
    assert "VDE-NET state=failed reason=url-reset-restart-required" in src
    assert "vde_reconnect.restart_now(" in src
