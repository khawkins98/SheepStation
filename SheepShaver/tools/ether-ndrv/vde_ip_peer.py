#!/usr/bin/env python3
"""Isolated private-VDE ARP/DHCP/IPv4/TCP-echo/UDP-multicast peer.

Clean-room userspace responder attached only to a caller-owned private VDE
switch via libvdeplug (no host tap, no external network). Supports:
  - DHCP DISCOVER/OFFER and REQUEST/ACK (assigns 10.99.0.2/24, peer 10.99.0.1)
  - ARP reply for peer IP (10.99.0.1 -> 52:54:00:12:34:57)
  - Single-completion TCP echo server on a caller-selected port (with RST on
    other ports so pre-loss and post-loss ports stay strictly disjoint)
  - UDP multicast join/leave/stale/fence test responder on port 7779 -> 7780
"""
from __future__ import annotations

import argparse
import ctypes as c
import ctypes.util
from dataclasses import dataclass
import json
import os
from pathlib import Path
import select
import socket
import struct
import sys
import time

GUEST_MAC = bytes.fromhex("525400123456")
PEER_MAC = bytes.fromhex("525400123457")
BCAST_MAC = b"\xff\xff\xff\xff\xff\xff"
DHCP_MAGIC = bytes.fromhex("63825363")

ETH_ARP = 0x0806
ETH_IPV4 = 0x0800
IP_PROTO_TCP = 6
IP_PROTO_UDP = 17

TCP_FIN = 0x01
TCP_SYN = 0x02
TCP_RST = 0x04
TCP_PSH = 0x08
TCP_ACK = 0x10


def inet_checksum(data: bytes) -> int:
    if len(data) & 1:
        data = data + b"\x00"
    total = 0
    for i in range(0, len(data), 2):
        total += (data[i] << 8) | data[i + 1]
    while total >> 16:
        total = (total & 0xFFFF) + (total >> 16)
    return (~total) & 0xFFFF


def ipv4_bytes(text: str) -> bytes:
    return socket.inet_aton(text)


def ipv4_text(raw: bytes) -> str:
    return socket.inet_ntoa(raw)


def ipv4_to_mcast_mac(ip_raw: bytes) -> bytes:
    if len(ip_raw) != 4 or (ip_raw[0] & 0xF0) != 0xE0:
        raise ValueError(f"not an IPv4 multicast address: {ip_raw!r}")
    return bytes([0x01, 0x00, 0x5E, ip_raw[1] & 0x7F, ip_raw[2], ip_raw[3]])


def pad_eth(frame: bytes) -> bytes:
    return frame if len(frame) >= 60 else frame + b"\x00" * (60 - len(frame))


def build_ipv4_frame(
    dst_mac: bytes,
    src_mac: bytes,
    src_ip: bytes,
    dst_ip: bytes,
    proto: int,
    payload: bytes,
    *,
    ident: int = 1,
    ttl: int = 64,
) -> bytes:
    total_len = 20 + len(payload)
    hdr_no_csum = struct.pack(
        "!BBHHHBBH4s4s",
        0x45, 0, total_len, ident & 0xFFFF, 0x4000, ttl, proto, 0, src_ip, dst_ip,
    )
    csum = inet_checksum(hdr_no_csum)
    hdr = struct.pack(
        "!BBHHHBBH4s4s",
        0x45, 0, total_len, ident & 0xFFFF, 0x4000, ttl, proto, csum, src_ip, dst_ip,
    )
    return pad_eth(dst_mac + src_mac + struct.pack("!H", ETH_IPV4) + hdr + payload)


def build_udp_frame(
    dst_mac: bytes,
    src_mac: bytes,
    src_ip: bytes,
    dst_ip: bytes,
    src_port: int,
    dst_port: int,
    payload: bytes,
    *,
    ident: int = 1,
) -> bytes:
    udp_len = 8 + len(payload)
    udp_no_csum = struct.pack("!HHHH", src_port, dst_port, udp_len, 0) + payload
    pseudo = struct.pack("!4s4sBBH", src_ip, dst_ip, 0, IP_PROTO_UDP, udp_len)
    csum = inet_checksum(pseudo + udp_no_csum)
    if csum == 0:
        csum = 0xFFFF
    udp = struct.pack("!HHHH", src_port, dst_port, udp_len, csum) + payload
    return build_ipv4_frame(dst_mac, src_mac, src_ip, dst_ip, IP_PROTO_UDP, udp, ident=ident)


def build_tcp_frame(
    dst_mac: bytes,
    src_mac: bytes,
    src_ip: bytes,
    dst_ip: bytes,
    src_port: int,
    dst_port: int,
    seq: int,
    ack: int,
    flags: int,
    payload: bytes = b"",
    *,
    window: int = 32768,
    options: bytes = b"",
    ident: int = 1,
) -> bytes:
    if len(options) % 4 != 0:
        options = options + b"\x00" * (4 - (len(options) % 4))
    data_offset = (20 + len(options)) // 4
    tcp_no_csum = (
        struct.pack(
            "!HHIIBBHHH",
            src_port,
            dst_port,
            seq & 0xFFFFFFFF,
            ack & 0xFFFFFFFF,
            (data_offset << 4),
            flags,
            window,
            0,
            0,
        )
        + options
        + payload
    )
    pseudo = struct.pack("!4s4sBBH", src_ip, dst_ip, 0, IP_PROTO_TCP, len(tcp_no_csum))
    csum = inet_checksum(pseudo + tcp_no_csum)
    tcp = (
        struct.pack(
            "!HHIIBBHHH",
            src_port,
            dst_port,
            seq & 0xFFFFFFFF,
            ack & 0xFFFFFFFF,
            (data_offset << 4),
            flags,
            window,
            csum,
            0,
        )
        + options
        + payload
    )
    return build_ipv4_frame(dst_mac, src_mac, src_ip, dst_ip, IP_PROTO_TCP, tcp, ident=ident)


@dataclass
class TcpConn:
    peer_seq: int
    guest_next_seq: int
    echoed: bytearray
    completions: int = 0
    fin_sent: bool = False


class VdeIpEngine:
    """Pure-Python frame processor for offline unit tests and live VDE runs."""

    def __init__(
        self,
        *,
        peer_ip: str = "10.99.0.1",
        guest_ip: str = "10.99.0.2",
        netmask: str = "255.255.255.0",
        tcp_port: int | None = 7777,
        udp_port: int = 7779,
        mcast_port: int = 7780,
        peer_mac: bytes = PEER_MAC,
        guest_mac: bytes = GUEST_MAC,
    ):
        self.peer_ip = ipv4_bytes(peer_ip)
        self.guest_ip = ipv4_bytes(guest_ip)
        self.netmask = ipv4_bytes(netmask)
        self.tcp_port = tcp_port
        self.udp_port = udp_port
        self.mcast_port = mcast_port
        self.peer_mac = peer_mac
        self.guest_mac = guest_mac
        self.ip_ident = 1
        self.next_isn = 0x10203040
        self.conns: dict[tuple[bytes, int], TcpConn] = {}
        self.echo_events: list[dict] = []

    def _next_id(self) -> int:
        val = self.ip_ident
        self.ip_ident = (self.ip_ident + 1) & 0xFFFF
        return val or 1

    def build_multicast_udp(self, group_ip: str, payload: bytes) -> bytes:
        grp = ipv4_bytes(group_ip)
        return build_udp_frame(
            ipv4_to_mcast_mac(grp),
            self.peer_mac,
            self.peer_ip,
            grp,
            self.udp_port,
            self.mcast_port,
            payload,
            ident=self._next_id(),
        )

    def handle_frame(self, frame: bytes) -> tuple[list[bytes], list[dict]]:
        if len(frame) < 14:
            return [], []
        dst_mac = frame[0:6]
        src_mac = frame[6:12]
        ethertype = struct.unpack("!H", frame[12:14])[0]
        if src_mac == self.peer_mac:
            return [], []
        if dst_mac not in (self.peer_mac, BCAST_MAC) and not (dst_mac[0] & 1):
            return [], []
        if ethertype == ETH_ARP:
            return self._handle_arp(frame[14:], src_mac)
        if ethertype == ETH_IPV4:
            return self._handle_ipv4(frame[14:], src_mac)
        return [], []

    def _handle_arp(self, payload: bytes, src_mac: bytes) -> tuple[list[bytes], list[dict]]:
        if len(payload) < 28:
            return [], []
        htype, ptype, hlen, plen, op = struct.unpack("!HHBBH", payload[:8])
        if htype != 1 or ptype != ETH_IPV4 or hlen != 6 or plen != 4 or op != 1:
            return [], []
        sha, spa, _tha, tpa = payload[8:14], payload[14:18], payload[18:24], payload[24:28]
        if tpa != self.peer_ip:
            return [], []
        reply = (
            src_mac
            + self.peer_mac
            + struct.pack("!H", ETH_ARP)
            + struct.pack("!HHBBH", 1, ETH_IPV4, 6, 4, 2)
            + self.peer_mac
            + self.peer_ip
            + sha
            + spa
        )
        return [pad_eth(reply)], [{"event": "arp-reply", "for": ipv4_text(spa)}]

    def _handle_ipv4(self, pkt: bytes, src_mac: bytes) -> tuple[list[bytes], list[dict]]:
        if len(pkt) < 20:
            return [], []
        ver_ihl = pkt[0]
        if (ver_ihl >> 4) != 4:
            return [], []
        ihl = (ver_ihl & 0x0F) * 4
        total_len = struct.unpack("!H", pkt[2:4])[0]
        if ihl < 20 or total_len < ihl or total_len > len(pkt):
            return [], []
        proto = pkt[9]
        src_ip = pkt[12:16]
        dst_ip = pkt[16:20]
        body = pkt[ihl:total_len]
        if proto == IP_PROTO_UDP:
            return self._handle_udp(src_mac, src_ip, dst_ip, body)
        if proto == IP_PROTO_TCP and dst_ip == self.peer_ip:
            return self._handle_tcp(src_mac, src_ip, body)
        return [], []

    def _handle_udp(
        self, src_mac: bytes, src_ip: bytes, dst_ip: bytes, body: bytes
    ) -> tuple[list[bytes], list[dict]]:
        if len(body) < 8:
            return [], []
        src_port, dst_port, udp_len, _csum = struct.unpack("!HHHH", body[:8])
        if udp_len < 8 or udp_len > len(body):
            return [], []
        payload = body[8:udp_len]
        if src_port == 68 and dst_port == 67:
            return self._handle_dhcp(src_mac, payload)
        if dst_ip == self.peer_ip and dst_port == self.udp_port:
            return self._handle_mcast_control(src_mac, src_ip, payload)
        return [], []

    def _handle_dhcp(self, src_mac: bytes, dhcp: bytes) -> tuple[list[bytes], list[dict]]:
        if len(dhcp) < 240 or dhcp[0] != 1 or dhcp[236:240] != DHCP_MAGIC:
            return [], []
        xid = dhcp[4:8]
        flags = struct.unpack("!H", dhcp[10:12])[0]
        chaddr = dhcp[28:44]
        msg_type = None
        idx = 240
        while idx < len(dhcp):
            opt = dhcp[idx]
            idx += 1
            if opt == 255:
                break
            if opt == 0:
                continue
            if idx >= len(dhcp):
                break
            olen = dhcp[idx]
            idx += 1
            val = dhcp[idx : idx + olen]
            idx += olen
            if opt == 53 and len(val) == 1:
                msg_type = val[0]
        if msg_type not in (1, 3):
            return [], []
        reply_type = 2 if msg_type == 1 else 5
        options = (
            bytes([53, 1, reply_type])
            + bytes([54, 4]) + self.peer_ip
            + bytes([51, 4]) + struct.pack("!I", 3600)
            + bytes([1, 4]) + self.netmask
            + bytes([3, 4]) + self.peer_ip
            + bytes([6, 4]) + self.peer_ip
            + bytes([255])
        )
        bootp = (
            struct.pack("!BBBB", 2, 1, 6, 0)
            + xid
            + struct.pack("!HH", 0, flags)
            + b"\x00\x00\x00\x00"
            + self.guest_ip
            + self.peer_ip
            + b"\x00\x00\x00\x00"
            + chaddr
            + b"\x00" * 192
            + DHCP_MAGIC
            + options
        )
        dst_mac = BCAST_MAC if (flags & 0x8000) or msg_type == 1 else src_mac
        dst_ip = b"\xff\xff\xff\xff" if dst_mac == BCAST_MAC else self.guest_ip
        frame = build_udp_frame(
            dst_mac, self.peer_mac, self.peer_ip, dst_ip, 67, 68, bootp, ident=self._next_id(),
        )
        ev_name = "dhcp-offer" if reply_type == 2 else "dhcp-ack"
        return [frame], [{"event": ev_name, "guest_ip": ipv4_text(self.guest_ip), "xid": xid.hex()}]

    def _handle_mcast_control(
        self, src_mac: bytes, src_ip: bytes, payload: bytes
    ) -> tuple[list[bytes], list[dict]]:
        text = payload.decode("ascii", errors="replace").strip()
        parts = text.split(":")
        out: list[bytes] = []
        if len(parts) == 6 and parts[0] == "JOIN":
            gen, grp_active, n_join, grp_stale, n_stale = parts[1:]
            # Emit stale-group frames BEFORE active-group frames so a broken filter
            # delivers the stale nonce before the guest exits its receive loop.
            for _ in range(2):
                out.append(self.build_multicast_udp(grp_stale, f"STALE:{n_stale}\n".encode("ascii")))
            for _ in range(2):
                out.append(self.build_multicast_udp(grp_active, f"MCAST:{n_join}\n".encode("ascii")))
            return out, [{
                "event": "mcast-join-served",
                "gen": int(gen) if gen.isdigit() else gen,
                "group": grp_active,
                "stale_group": grp_stale,
                "nonce": n_join,
                "stale_nonce": n_stale,
            }]
        if len(parts) == 5 and parts[0] == "LEAVE":
            gen, grp_active, n_left, n_fence = parts[1:]
            for _ in range(3):
                out.append(self.build_multicast_udp(grp_active, f"LEFT:{n_left}\n".encode("ascii")))
            out.append(
                build_udp_frame(
                    src_mac,
                    self.peer_mac,
                    self.peer_ip,
                    src_ip,
                    self.udp_port,
                    self.mcast_port,
                    f"FENCE:{n_fence}\n".encode("ascii"),
                    ident=self._next_id(),
                )
            )
            return out, [{
                "event": "mcast-leave-served",
                "gen": int(gen) if gen.isdigit() else gen,
                "group": grp_active,
                "nonce_left": n_left,
                "nonce_fence": n_fence,
            }]
        return [], []

    def _handle_tcp(
        self, src_mac: bytes, src_ip: bytes, body: bytes
    ) -> tuple[list[bytes], list[dict]]:
        if len(body) < 20:
            return [], []
        src_port, dst_port, seq, ack, off_res, flags, _win, _csum, _urg = struct.unpack(
            "!HHIIBBHHH", body[:20]
        )
        hdr_len = (off_res >> 4) * 4
        if hdr_len < 20 or hdr_len > len(body):
            return [], []
        payload = body[hdr_len:]
        key = (src_ip, src_port)

        if flags & TCP_RST:
            self.conns.pop(key, None)
            return [], []

        if self.tcp_port is None or dst_port != self.tcp_port:
            if flags & TCP_SYN:
                rst = build_tcp_frame(
                    src_mac, self.peer_mac, self.peer_ip, src_ip,
                    dst_port, src_port, 0, (seq + 1) & 0xFFFFFFFF, TCP_RST | TCP_ACK,
                    ident=self._next_id(),
                )
                return [rst], [{"event": "tcp-rst-other-port", "port": dst_port, "guest_port": src_port}]
            return [], []

        if (flags & TCP_SYN) and not (flags & TCP_ACK):
            isn = self.next_isn
            self.next_isn = (self.next_isn + 0x10001) & 0xFFFFFFFF
            conn = TcpConn(peer_seq=(isn + 1) & 0xFFFFFFFF, guest_next_seq=(seq + 1) & 0xFFFFFFFF,
                           echoed=bytearray())
            self.conns[key] = conn
            syn_ack = build_tcp_frame(
                src_mac, self.peer_mac, self.peer_ip, src_ip,
                dst_port, src_port, isn, conn.guest_next_seq, TCP_SYN | TCP_ACK,
                options=b"\x02\x04\x05\xb4", ident=self._next_id(),
            )
            return [syn_ack], [{"event": "tcp-connect", "port": dst_port, "guest_port": src_port}]

        conn = self.conns.get(key)
        if conn is None:
            return [], []

        out: list[bytes] = []
        events: list[dict] = []

        if payload:
            if seq == conn.guest_next_seq:
                conn.guest_next_seq = (conn.guest_next_seq + len(payload)) & 0xFFFFFFFF
                conn.echoed.extend(payload)
                echo_seq = conn.peer_seq
                conn.peer_seq = (conn.peer_seq + len(payload)) & 0xFFFFFFFF
                send_flags = TCP_PSH | TCP_ACK
                if conn.echoed.endswith(b"\n") and not conn.fin_sent:
                    send_flags |= TCP_FIN
                    conn.peer_seq = (conn.peer_seq + 1) & 0xFFFFFFFF
                    conn.fin_sent = True
                    conn.completions += 1
                    ev = {
                        "event": "tcp-echo",
                        "port": dst_port,
                        "guest_port": src_port,
                        "payload": conn.echoed.decode("ascii", errors="replace").strip(),
                        "bytes": len(conn.echoed),
                        "completions": conn.completions,
                    }
                    events.append(ev)
                    self.echo_events.append(ev)
                out.append(
                    build_tcp_frame(
                        src_mac, self.peer_mac, self.peer_ip, src_ip,
                        dst_port, src_port, echo_seq, conn.guest_next_seq, send_flags,
                        payload, ident=self._next_id(),
                    )
                )
            else:
                # Duplicate/retransmitted segment: acknowledge current sequence without
                # echoing a second time (single-completion invariant).
                out.append(
                    build_tcp_frame(
                        src_mac, self.peer_mac, self.peer_ip, src_ip,
                        dst_port, src_port, conn.peer_seq, conn.guest_next_seq, TCP_ACK,
                        ident=self._next_id(),
                    )
                )

        if flags & TCP_FIN:
            if seq + len(payload) == conn.guest_next_seq:
                conn.guest_next_seq = (conn.guest_next_seq + 1) & 0xFFFFFFFF
            fin_flags = TCP_ACK if conn.fin_sent else (TCP_FIN | TCP_ACK)
            seq_to_send = conn.peer_seq
            if not conn.fin_sent:
                conn.peer_seq = (conn.peer_seq + 1) & 0xFFFFFFFF
                conn.fin_sent = True
            out.append(
                build_tcp_frame(
                    src_mac, self.peer_mac, self.peer_ip, src_ip,
                    dst_port, src_port, seq_to_send, conn.guest_next_seq, fin_flags,
                    ident=self._next_id(),
                )
            )
            events.append({"event": "tcp-close", "port": dst_port, "guest_port": src_port})
            self.conns.pop(key, None)

        return out, events


def _load_vdeplug():
    library = ctypes.util.find_library("vdeplug")
    if not library:
        raise SystemExit("libvdeplug is required")
    lib = c.CDLL(library)
    ptr = c.c_void_p
    for name, out, types in [
        ("vde_open_real", ptr, [c.c_char_p, c.c_char_p, c.c_int, ptr]),
        ("vde_datafd", c.c_int, [ptr]),
        ("vde_close", c.c_int, [ptr]),
        ("vde_send", c.c_ssize_t, [ptr, ptr, c.c_size_t, c.c_int]),
        ("vde_recv", c.c_ssize_t, [ptr, ptr, c.c_size_t, c.c_int]),
    ]:
        fn = getattr(lib, name)
        fn.restype = out
        fn.argtypes = types
    return lib


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("socket", type=Path, help="private VDE switch directory")
    parser.add_argument("--label", default="i205-vde-ip-peer")
    parser.add_argument("--tcp-port", type=int, default=7777)
    parser.add_argument("--no-tcp", action="store_true")
    parser.add_argument("--udp-port", type=int, default=7779)
    parser.add_argument("--mcast-port", type=int, default=7780)
    parser.add_argument("--expect-echoes", type=int, default=0,
                        help="exit 0 once this many TCP echo completions have been served")
    parser.add_argument("--expect-mcast-leave", action="store_true",
                        help="exit 0 once a mcast LEAVE+fence cycle has been served")
    parser.add_argument("--burst-mcast", default="",
                        help="GROUP_IP:NONCE to burst immediately on attach (restart stale test)")
    parser.add_argument("--timeout", type=float, default=120.0)
    args = parser.parse_args(argv)

    lib = _load_vdeplug()
    conn = lib.vde_open_real(os.fsencode(args.socket), os.fsencode(args.label), 1, None)
    if not conn:
        raise SystemExit("vde connect failed")
    fd = lib.vde_datafd(conn)
    engine = VdeIpEngine(
        tcp_port=None if args.no_tcp else args.tcp_port,
        udp_port=args.udp_port,
        mcast_port=args.mcast_port,
    )
    start = time.monotonic()

    def emit(row: dict) -> None:
        print(json.dumps({"t": round(time.monotonic() - start, 3), **row}), flush=True)

    def send_frame(frame: bytes) -> None:
        if lib.vde_send(conn, frame, len(frame), 0) != len(frame):
            raise OSError("VDE peer failed to send complete frame")

    leave_served = False
    try:
        emit({"event": "peer-attached", "label": args.label, "socket": str(args.socket),
              "tcp_port": engine.tcp_port})
        if args.burst_mcast:
            group_ip, nonce = args.burst_mcast.split(":", 1)
            for idx in range(5):
                send_frame(engine.build_multicast_udp(group_ip, f"BURST:{nonce}:{idx}\n".encode("ascii")))
                time.sleep(0.05)
            emit({"event": "mcast-burst-sent", "group": group_ip, "nonce": nonce, "count": 5})
            return 0

        while time.monotonic() - start < args.timeout:
            if not select.select([fd], [], [], 0.25)[0]:
                continue
            buf = c.create_string_buffer(2048)
            n = lib.vde_recv(conn, buf, len(buf), 0)
            if n <= 0:
                emit({"event": "peer-eof", "n": n})
                break
            replies, events = engine.handle_frame(buf.raw[:n])
            for reply in replies:
                send_frame(reply)
            for ev in events:
                emit(ev)
                if ev.get("event") == "mcast-leave-served":
                    leave_served = True
            if args.expect_echoes > 0 and len(engine.echo_events) >= args.expect_echoes:
                # Allow a short drain window for the guest's final ACK/FIN.
                drain_end = time.monotonic() + 0.8
                while time.monotonic() < drain_end:
                    if select.select([fd], [], [], 0.1)[0]:
                        n2 = lib.vde_recv(conn, buf, len(buf), 0)
                        if n2 > 0:
                            r2, e2 = engine.handle_frame(buf.raw[:n2])
                            for rep in r2:
                                send_frame(rep)
                            for ev2 in e2:
                                emit(ev2)
                emit({"event": "peer-complete", "echoes": len(engine.echo_events)})
                return 0
            if args.expect_mcast_leave and leave_served:
                time.sleep(0.5)
                emit({"event": "peer-complete", "mcast_leave_served": True})
                return 0
        emit({"event": "peer-timeout", "echoes": len(engine.echo_events), "mcast_leave": leave_served})
        return 4
    finally:
        lib.vde_close(conn)


if __name__ == "__main__":
    raise SystemExit(main())
