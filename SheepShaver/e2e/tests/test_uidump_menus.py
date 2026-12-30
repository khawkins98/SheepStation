"""Offline unit tests for PR 1c MenuBar/Menu/MenuItem parsing and RPC ui_snapshot (#3537)."""
from __future__ import annotations

import json
import socket
import struct
import threading

import pytest

from sse2e import rpc, uidump


def _pr1c_snapshot_payload() -> dict:
    return {
        "schemaVersion": 1,
        "backend": "A",
        "nonce": "n1",
        "ticks": 9001,
        "sysVersion": "9.2.2",
        "coords": "global",
        "text": "utf-8",
        "screen": {"width": 800, "height": 600, "depth": 32},
        "menuBar": {
            "height": 20,
            "lastRight": 310,
            "menus": [
                {
                    "id": 128,
                    "menuLeft": 10,
                    "menuWidth": 180,
                    "menuHeight": 120,
                    "menuTitleRight": 36,
                    "enabled": True,
                    "role": "apple",
                    "title": "\uf8ff",
                    "items": [
                        {
                            "index": 1,
                            "enabled": True,
                            "text": "About This Computer",
                            "iconOrScript": 0,
                            "markChar": 0,
                            "style": 0,
                        },
                    ],
                },
                {
                    "id": 257,
                    "menuLeft": 36,
                    "menuWidth": 140,
                    "menuHeight": 110,
                    "menuTitleRight": 74,
                    "enabled": True,
                    "title": "File",
                    "items": [
                        {
                            "index": 1,
                            "enabled": True,
                            "text": "New Folder",
                            "cmdKey": "N",
                            "iconOrScript": 0,
                            "markChar": 0,
                            "style": 0,
                        },
                        {
                            "index": 2,
                            "enabled": False,
                            "text": "-",
                            "iconOrScript": 0,
                            "markChar": 0,
                            "style": 0,
                        },
                        {
                            "index": 3,
                            "enabled": True,
                            "text": "Label",
                            "submenu": 200,
                            "iconOrScript": 0,
                            "style": 0,
                        },
                        {
                            "index": 4,
                            "enabled": True,
                            "text": "Scripted",
                            "iconOrScript": 5,
                            "style": 1,
                        },
                    ],
                },
                {
                    "id": 259,
                    "menuLeft": 74,
                    "menuWidth": 130,
                    "menuHeight": 80,
                    "menuTitleRight": 118,
                    "enabled": True,
                    "title": "View",
                    "items": [
                        {
                            "index": 1,
                            "enabled": True,
                            "text": "as Icons",
                            "iconOrScript": 0,
                            "markChar": 0x12,
                            "style": 1,
                        },
                        {
                            "index": 2,
                            "enabled": False,
                            "text": "as Buttons",
                            "iconOrScript": 0,
                            "markChar": 0,
                            "style": 0,
                        },
                    ],
                },
                {
                    "id": -16490,
                    "menuLeft": 118,
                    "menuWidth": 120,
                    "menuHeight": -1,
                    "menuTitleRight": 310,
                    "enabled": True,
                    "title": "Help",
                    "items": [
                        {
                            "index": 1,
                            "enabled": True,
                            "text": "Mac Help",
                            "cmdKey": "?",
                            "iconOrScript": 0,
                            "markChar": 0,
                            "style": 0,
                        },
                    ],
                },
            ],
            "submenus": [
                {
                    "id": 200,
                    "menuWidth": 110,
                    "menuHeight": 64,
                    "enabled": True,
                    "title": "Label",
                    "items": [
                        {
                            "index": 1,
                            "enabled": True,
                            "text": "None",
                            "iconOrScript": 0,
                            "markChar": 0x12,
                            "style": 0,
                        },
                        {
                            "index": 2,
                            "enabled": True,
                            "text": "Essential",
                            "iconOrScript": 1,
                            "markChar": 0,
                            "style": 2,
                        },
                    ],
                },
            ],
        },
        "windows": [],
    }


def test_pr1c_menubar_menu_and_item_fields_parse_cleanly():
    snap = uidump.Snapshot(_pr1c_snapshot_payload())
    mb = snap.menu_bar
    assert mb is not None
    assert mb.height == 20
    assert mb.last_right == 310
    assert len(mb.menus) == 4
    assert len(mb.submenus) == 1

    apple = mb.menu("Apple")
    assert apple is not None and apple.role == "apple"
    assert apple.left == 10 and apple.title_right == 36
    assert apple.title_center_x == 23
    assert apple.title_bounds == uidump.Rect(10, 0, 36, 20)

    file_menu = mb.menu("File")
    assert file_menu is not None
    assert file_menu.title_center == (55, 10)
    new_folder = file_menu.item("New Folder")
    assert new_folder is not None
    assert new_folder.cmd_key == "N"
    assert new_folder.has_cmd_key is True
    assert new_folder.icon_or_script == 0
    assert new_folder.mark_char == 0
    assert new_folder.style == 0
    assert new_folder.is_separator is False

    sep = file_menu.items[1]
    assert sep.is_separator is True and sep.enabled is False

    label = file_menu.item("Label")
    assert label is not None
    assert label.submenu == 200
    assert label.has_submenu is True
    assert label.has_cmd_key is False
    assert label.mark_char is None  # omitted for cmdChar == 0x1B

    scripted = file_menu.item("Scripted")
    assert scripted is not None
    assert scripted.icon_or_script == 5
    assert scripted.style == 1
    assert scripted.mark_char is None  # omitted for 0x1C..0x1E

    view = mb.menu("View")
    assert view is not None
    as_icons = view.item("as Icons")
    assert as_icons is not None and as_icons.is_checked is True and as_icons.style == 1

    help_menu = mb.menu_by_id(-16490)
    assert help_menu is not None and help_menu.title == "Help" and help_menu.height == -1

    sub = mb.submenu(200)
    assert sub is not None and sub.title == "Label"
    assert sub.left is None and sub.title_right is None
    assert sub.title_center_x is None and sub.title_bounds is None
    assert [it.text for it in sub.items] == ["None", "Essential"]
    assert sub.items[0].is_checked is True
    assert sub.items[1].icon_or_script == 1 and sub.items[1].style == 2
    assert mb.submenu(999) is None


def test_legacy_menubar_fields_default_to_none_and_empty_tuple():
    snap = uidump.Snapshot({
        "backend": "A",
        "menuBar": {
            "height": 20,
            "menus": [
                {
                    "id": 129,
                    "title": "File",
                    "enabled": True,
                    "items": [
                        {"index": 1, "text": "Open", "enabled": True, "cmdKey": "O"},
                    ],
                },
            ],
        },
        "windows": [],
    })
    mb = snap.menu_bar
    assert mb is not None
    assert mb.last_right is None
    assert mb.submenus == ()
    m = mb.menus[0]
    assert m.title_right is None
    assert m.title_center_x is None
    assert m.title_bounds is None
    assert mb.title_bounds_for(m) is None
    it = m.items[0]
    assert it.icon_or_script is None
    assert it.mark_char is None
    assert it.style is None
    assert it.is_checked is False


def test_menubar_derives_title_bounds_from_next_menu_and_last_right():
    mb = uidump.MenuBar({
        "height": 22,
        "lastRight": 180,
        "menus": [
            {"id": 1, "menuLeft": 10, "title": "Apple", "items": []},
            {"id": 2, "menuLeft": 40, "title": "File", "items": []},
            {"id": 3, "menuLeft": 90, "title": "Edit", "items": []},
        ],
    })
    assert mb.title_bounds_for(mb.menus[0]) == uidump.Rect(10, 0, 40, 22)
    assert mb.title_bounds_for(mb.menus[1]) == uidump.Rect(40, 0, 90, 22)
    assert mb.title_bounds_for(mb.menus[2]) == uidump.Rect(90, 0, 180, 22)


def _serve_once_ui_snapshot(server_stream: socket.socket, received_frames: list[bytes], reply_json: str) -> None:
    try:
        header = bytearray()
        while len(header) < 12:
            chunk = server_stream.recv(12 - len(header))
            if not chunk:
                return
            header.extend(chunk)
        start, method, tag = struct.unpack("!3i", bytes(header))
        frame = bytearray(header)
        if tag == rpc.RPC_TYPE_STRING:
            len_buf = bytearray()
            while len(len_buf) < 4:
                len_buf.extend(server_stream.recv(4 - len(len_buf)))
            str_len = struct.unpack("!i", bytes(len_buf))[0]
            frame.extend(len_buf)
            rest = bytearray()
            while len(rest) < str_len + 4:
                rest.extend(server_stream.recv(str_len + 4 - len(rest)))
            frame.extend(rest)
        received_frames.append(bytes(frame))
        encoded = reply_json.encode("utf-8")
        server_stream.sendall(
            struct.pack("!3i", rpc.RPC_MESSAGE_REPLY, rpc.RPC_TYPE_STRING, len(encoded))
            + encoded
            + struct.pack("!2i", rpc.RPC_MESSAGE_END, rpc.RPC_MESSAGE_ACK)
        )
    finally:
        server_stream.close()


def test_rpc_ui_snapshot_zero_arg_and_nonce_echo_and_large_payload():
    # 1. 0-arg compatibility (nonce=None sends exact 12-byte START, 17, END frame).
    client_sock, server_sock = socket.socketpair()
    frames: list[bytes] = []
    payload = json.dumps({"schemaVersion": 1, "nonce": "rpc", "windows": []})
    t = threading.Thread(target=_serve_once_ui_snapshot, args=(server_sock, frames, payload))
    t.start()
    try:
        with rpc.RpcClient(client_sock) as client:
            res = client.ui_snapshot()
    finally:
        t.join(timeout=2.0)
    assert res["nonce"] == "rpc"
    assert struct.unpack("!3i", frames[0]) == (
        rpc.RPC_MESSAGE_START,
        rpc.METHOD_UI_SNAPSHOT,
        rpc.RPC_MESSAGE_END,
    )

    # 2. Optional string nonce + large (> 64 KiB) unbounded JSON reply parsing.
    client_sock2, server_sock2 = socket.socketpair()
    frames2: list[bytes] = []
    big_text = "x" * 70_000
    payload2 = json.dumps({
        "schemaVersion": 1,
        "nonce": "req-42",
        "windows": [{"index": 0, "title": big_text}],
    })
    t2 = threading.Thread(target=_serve_once_ui_snapshot, args=(server_sock2, frames2, payload2))
    t2.start()
    try:
        with rpc.RpcClient(client_sock2) as client:
            res2 = client.ui_snapshot(nonce="req-42")
    finally:
        t2.join(timeout=2.0)
    assert res2["nonce"] == "req-42"
    assert len(res2["windows"][0]["title"]) == 70_000
    # Verify wire format of optional string arg.
    raw_frame = frames2[0]
    s, m, tag, nlen = struct.unpack("!4i", raw_frame[:16])
    assert (s, m, tag, nlen) == (rpc.RPC_MESSAGE_START, rpc.METHOD_UI_SNAPSHOT, rpc.RPC_TYPE_STRING, 6)
    assert raw_frame[16:22] == b"req-42"
    assert struct.unpack("!i", raw_frame[22:26])[0] == rpc.RPC_MESSAGE_END

    # 3. Nonce mismatch fails closed with RpcError.
    client_sock3, server_sock3 = socket.socketpair()
    t3 = threading.Thread(
        target=_serve_once_ui_snapshot,
        args=(server_sock3, [], json.dumps({"schemaVersion": 1, "nonce": "stale"})),
    )
    t3.start()
    try:
        with rpc.RpcClient(client_sock3) as client:
            with pytest.raises(rpc.RpcError, match="nonce mismatch"):
                client.ui_snapshot(nonce="fresh-1")
    finally:
        t3.join(timeout=2.0)


def test_last_left_hand_title_ends_at_last_right_not_at_the_application_menu():
    """Live 9.2.2 Finder: Help reports the far-right application menu's left as its own right."""
    raw = {"height": 20, "lastRight": 318, "menus": [
        {"id": 260, "menuLeft": 218, "menuTitleRight": 277, "title": "Special", "items": []},
        {"id": -16490, "menuLeft": 277, "menuTitleRight": 556, "title": "Help", "items": []},
        {"id": -16489, "menuLeft": 556, "menuTitleRight": 318, "title": "Finder", "items": []},
    ]}
    mb = uidump.MenuBar(raw)
    assert mb.title_bounds_for(mb.menus[0]) == uidump.Rect(218, 0, 277, 20)
    assert mb.title_bounds_for(mb.menus[1]) == uidump.Rect(277, 0, 318, 20)
    assert mb.title_bounds_for(mb.menus[2]) is None
