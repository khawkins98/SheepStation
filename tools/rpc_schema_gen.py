#!/usr/bin/env python3
"""Deterministic code generator and drift checker for the RPC and SHM wire schema.

Single source of truth: tools/rpc_schema.json.
Generated targets:
  - SheepShaver/src/Unix/rpc.h
  - SheepShaver/src/include/console_frame.h
  - SheepStation/src-tauri/src/rpc_client.rs (marked generated block)
  - SheepStation/src-tauri/src/console_frame.rs (marked generated block)
  - SheepShaver/e2e/sse2e/_rpc_schema.py
"""
from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parents[1]
DEFAULT_SCHEMA_PATH = REPO_ROOT / "tools" / "rpc_schema.json"

RUST_RPC_BEGIN = "// BEGIN GENERATED RPC SCHEMA (tools/rpc_schema_gen.py)"
RUST_RPC_END = "// END GENERATED RPC SCHEMA (tools/rpc_schema_gen.py)"
RUST_SHM_BEGIN = "// BEGIN GENERATED SHM SCHEMA (tools/rpc_schema_gen.py)"
RUST_SHM_END = "// END GENERATED SHM SCHEMA (tools/rpc_schema_gen.py)"

VALID_TIERS = frozenset({
    "host_observed_readonly",
    "host_initiated_guest_query",
    "guest_cooperative",
    "host_control",
    "dev_only",
})


def load_schema(schema_path: Path = DEFAULT_SCHEMA_PATH) -> dict[str, Any]:
    data = json.loads(schema_path.read_text(encoding="utf-8"))
    validate_schema(data)
    return data


def validate_schema(schema: dict[str, Any]) -> None:
    if schema.get("schema_version") != 1:
        raise ValueError(f"unsupported schema_version: {schema.get('schema_version')!r}")

    tiers = set(schema.get("capability_tiers", {}).keys())
    if tiers != VALID_TIERS:
        raise ValueError(f"capability_tiers mismatch: {tiers!r} != {VALID_TIERS!r}")

    seen_ids: set[int] = set()
    seen_c_names: set[str] = set()
    seen_short_names: set[str] = set()
    retired_ids = {int(entry["id"]) for entry in schema.get("retired_methods", [])}
    for method in schema["rpc_methods"]:
        mid = int(method["id"])
        c_name = str(method["c_name"])
        short_name = str(method["short_name"])
        tier = str(method["capability_tier"])
        if mid <= 0:
            raise ValueError(f"method id must be positive: {mid}")
        if mid in retired_ids:
            raise ValueError(f"method id {mid} is marked retired")
        if mid in seen_ids:
            raise ValueError(f"duplicate method id {mid}")
        if c_name in seen_c_names:
            raise ValueError(f"duplicate c_name {c_name}")
        if short_name in seen_short_names:
            raise ValueError(f"duplicate short_name {short_name}")
        if tier not in VALID_TIERS:
            raise ValueError(f"unknown capability_tier {tier!r} on {c_name}")
        if not c_name.startswith("RPC_METHOD_"):
            raise ValueError(f"invalid c_name prefix on {c_name}")
        if not short_name.startswith("METHOD_"):
            raise ValueError(f"invalid short_name prefix on {short_name}")
        for opt_tier in method.get("option_tiers", {}).values():
            if opt_tier not in VALID_TIERS:
                raise ValueError(f"unknown option_tier {opt_tier!r} on {c_name}")
        seen_ids.add(mid)
        seen_c_names.add(c_name)
        seen_short_names.add(short_name)

    cf = schema["console_frame"]
    fields = cf["header_fields"]
    if len(fields) != 8:
        raise ValueError(f"console_frame.header_fields must have 8 u64 fields, got {len(fields)}")
    if cf["header_struct_format"] != "<8Q" or cf["header_size_bytes"] != 64:
        raise ValueError("console_frame header format must be <8Q (64 bytes)")


def render_rpc_h(schema: dict[str, Any]) -> str:
    errors_lines = []
    for entry in schema["rpc_errors"]:
        name = entry["name"]
        val = int(entry["value"])
        errors_lines.append(f"  {name:<36} = {val},")

    types_lines = []
    for entry in schema["rpc_types"]:
        name = entry["name"]
        val = int(entry["value"])
        types_lines.append(f"  {name:<20} = {val},")

    retired_by_id = {int(r["id"]): str(r["comment"]) for r in schema.get("retired_methods", [])}
    methods = sorted(schema["rpc_methods"], key=lambda m: int(m["id"]))
    method_lines: list[str] = []
    emitted_retired: set[int] = set()
    for m in methods:
        mid = int(m["id"])
        for rid in sorted(retired_by_id):
            if rid < mid and rid not in emitted_retired:
                method_lines.append(f"  // {retired_by_id[rid]}")
                emitted_retired.add(rid)
        if mid == 10:
            method_lines.append("")
            method_lines.append("  // C2.0 bidirectional RPC — SiliconSheep -> emulator (launcher commands)")
        tier = m["capability_tier"]
        comment = m.get("comment", "")
        method_lines.append(f"  {m['c_name']} = {mid},  // [{tier}] {comment}".rstrip())

    bounds = schema["framing_bounds"]
    max_str = int(bounds["MAX_RPC_STRING_BYTES"])
    max_arr = int(bounds["MAX_RPC_ARRAY_BYTES"])

    lines = [
        "/*",
        " *  rpc.h - Remote Procedure Calls",
        " *  Generated from tools/rpc_schema.json by tools/rpc_schema_gen.py -- DO NOT EDIT BY HAND.",
        " *",
        " *  Basilisk II (C) 1997-2008 Christian Bauer",
        " *  Contributed by Gwenole Beauchesne",
        " *",
        " *  This program is free software; you can redistribute it and/or modify",
        " *  it under the terms of the GNU General Public License as published by",
        " *  the Free Software Foundation; either version 2 of the License, or",
        " *  (at your option) any later version.",
        " *",
        " *  This program is distributed in the hope that it will be useful,",
        " *  but WITHOUT ANY WARRANTY; without even the implied warranty of",
        " *  MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the",
        " *  GNU General Public License for more details.",
        " *",
        " *  You should have received a copy of the GNU General Public License",
        " *  along with this program; if not, write to the Free Software",
        " *  Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA",
        " */",
        "",
        "#ifndef RPC_H",
        "#define RPC_H",
        "",
        f"#define RPC_SCHEMA_MAX_STRING_BYTES {max_str}U",
        f"#define RPC_SCHEMA_MAX_ARRAY_BYTES  {max_arr}U",
        "",
        "// Error Types",
        "enum {",
        *errors_lines,
        "};",
        "",
        "// Connection Handling",
        "typedef struct rpc_connection_t rpc_connection_t;",
        "extern rpc_connection_t *rpc_init_server(const char *ident);",
        "extern rpc_connection_t *rpc_init_client(const char *ident);",
        "extern const char *rpc_connection_socket_path(const rpc_connection_t *connection);",
        "extern int rpc_exit(rpc_connection_t *connection);",
        "extern int rpc_listen_socket(rpc_connection_t *connection);",
        "extern int rpc_listen_socket_nb(rpc_connection_t *connection);",
        "// Drop only the accepted peer while retaining the listening endpoint. This is",
        "// used after a timed-out client closes an untagged stream; accepting a fresh",
        "// connection is safer than decoding its late frame as the next call's reply.",
        "extern int rpc_disconnect_peer(rpc_connection_t *connection);",
        "// Multi-peer primitives for poll()-driven servers: accept non-blocking peers",
        "// that inherit the server's callback table, inspect their fds, and close each",
        "// peer independently without tearing down the listening socket.",
        "extern int rpc_server_fd(rpc_connection_t *connection);",
        "extern int rpc_connection_fd(rpc_connection_t *connection);",
        "extern rpc_connection_t *rpc_accept_peer_nb(rpc_connection_t *server);",
        "extern int rpc_close_peer(rpc_connection_t *peer);",
        "extern int rpc_listen(rpc_connection_t *connection);",
        "extern int rpc_dispatch(rpc_connection_t *connection);",
        "extern int rpc_wait_dispatch(rpc_connection_t *connection, int timeout);",
        "extern int rpc_connection_busy(rpc_connection_t *connection);",
        "",
        "// Message Passing",
        "enum {",
        *types_lines,
        "};",
        "typedef struct rpc_message_t rpc_message_t;",
        "extern int rpc_message_send_char(rpc_message_t *message, char c);",
        "extern int rpc_message_send_int32(rpc_message_t *message, int32_t value);",
        "extern int rpc_message_send_uint32(rpc_message_t *message, uint32_t value);",
        "extern int rpc_message_send_string(rpc_message_t *message, const char *str);",
        "extern int rpc_message_send_bytes(rpc_message_t *message, unsigned char *bytes, int count);",
        "extern int rpc_message_recv_char(rpc_message_t *message, char *ret);",
        "extern int rpc_message_recv_int32(rpc_message_t *message, int32_t *ret);",
        "extern int rpc_message_recv_uint32(rpc_message_t *message, uint32_t *ret);",
        "extern int rpc_message_recv_string(rpc_message_t *message, char **ret);",
        "extern int rpc_message_recv_bytes(rpc_message_t *message, unsigned char *bytes, int count);",
        "typedef int (*rpc_message_callback_t)(rpc_message_t *message, void *p_value);",
        "typedef struct {",
        "  int id;",
        "  int size;",
        "  rpc_message_callback_t send_callback;",
        "  rpc_message_callback_t recv_callback;",
        "} rpc_message_descriptor_t;",
        "extern int rpc_message_add_callbacks(const rpc_message_descriptor_t *descs, int n_descs);",
        "",
        "// Method Callbacks Handling",
        "typedef int (*rpc_method_callback_t)(rpc_connection_t *connection);",
        "typedef struct {",
        "  int id;",
        "  rpc_method_callback_t callback;",
        "} rpc_method_descriptor_t;",
        "extern int rpc_method_add_callbacks(rpc_connection_t *connection, const rpc_method_descriptor_t *descs, int n_descs);",
        "extern int rpc_method_remove_callback_id(rpc_connection_t *connection, int id);",
        "extern int rpc_method_remove_callbacks(rpc_connection_t *connection, const rpc_method_descriptor_t *descs, int n_descs);",
        "// Per-dispatch peer authorization hook; returning <= 0 sends RPC_MESSAGE_FAILURE",
        "// and aborts dispatch with RPC_ERROR_GENERIC before any method callback runs.",
        "typedef int (*rpc_peer_authorize_callback_t)(rpc_connection_t *connection);",
        "extern int rpc_set_peer_authorize_callback(rpc_connection_t *connection, rpc_peer_authorize_callback_t callback);",
        "",
        "// Remote Procedure Call (method invocation)",
        "extern int rpc_method_invoke(rpc_connection_t *connection, int method, ...);",
        "extern int rpc_method_wait_for_reply(rpc_connection_t *connection, ...);",
        "extern int rpc_method_get_args(rpc_connection_t *connection, ...);",
        "extern int rpc_method_get_no_args(rpc_connection_t *connection);",
        "extern int rpc_method_get_optional_string_arg(rpc_connection_t *connection, char **ret);",
        "extern int rpc_method_get_ascii_arg(rpc_connection_t *connection, char *out, int capacity);",
        "extern int rpc_method_send_reply(rpc_connection_t *connection, ...);",
        "extern int rpc_method_send_ack(rpc_connection_t *connection);",
        "// Positive sentinel returned by a server method callback that has consumed the request",
        "// arguments and transferred sending REPLY + END + ACK to an async worker thread.",
        "enum { RPC_DEFERRED_REPLY = 1 };",
        "extern int rpc_peer_is_same_uid(rpc_connection_t *connection);",
        "extern int rpc_peer_is_local_process(rpc_connection_t *connection, int pid);",
        "",
        "// Message Protocol — legacy (emulator -> GUI) and C2.0 bidirectional RPC",
        "enum {",
        *method_lines,
        "};",
        "",
        "// C2.0: server-side connection for receiving launcher commands",
        "extern rpc_connection_t *ns_rpc_server;",
        "",
        "#endif /* RPC_H */",
        "",
    ]
    return "\n".join(lines)


def render_console_frame_h(schema: dict[str, Any]) -> str:
    cf = schema["console_frame"]
    field_list = ", ".join(cf["header_fields"])
    lines = [
        "/* Generated from tools/rpc_schema.json by tools/rpc_schema_gen.py -- DO NOT EDIT BY HAND. */",
        "#ifndef NS_CONSOLE_FRAME_H",
        "#define NS_CONSOLE_FRAME_H",
        "",
        "#include <stdint.h>",
        "",
        "// Version 1 is local Apple Silicon little-endian. The wire message is exactly",
        "// this record and one read-only POSIX shared memory descriptor.",
        "typedef struct {",
        f"\tuint64_t {field_list};",
        "} ConsoleFrameHeader;",
        "",
        "enum {",
        f"\tCONSOLE_FRAME_VERSION = {int(cf['version'])},",
        f"\tCONSOLE_FRAME_MAX_DIMENSION = {int(cf['max_dimension'])},",
        f"\tCONSOLE_FRAME_MAX_PIXELS = {int(cf['max_pixels'])},",
        f"\tCONSOLE_FRAME_MAX_BYTES = {int(cf['max_bytes'])},",
        "};",
        "",
        "#ifdef __cplusplus",
        "#include <vector>",
        "",
        "// Host-owned, tightly packed BGRA8. No guest memory or SDL object crosses",
        "// the producer boundary. An epoch changes on mode changes and video teardown.",
        "struct ConsoleFrame {",
        "\tuint32_t width = 0;",
        "\tuint32_t height = 0;",
        "\tuint64_t generation = 0;",
        "\tuint64_t sequence = 0;",
        "\tstd::vector<uint32_t> bgra;",
        "};",
        "",
        "bool take_console_frame(uint32_t session, ConsoleFrame &frame);",
        "bool console_frame_enabled();",
        "void expire_console_frame_channel();",
        "#endif",
        "",
        "#endif",
        "",
    ]
    return "\n".join(lines)


def render_rust_rpc_block(schema: dict[str, Any]) -> str:
    bounds = schema["framing_bounds"]
    lines = [
        RUST_RPC_BEGIN,
        "#[allow(dead_code)]",
        "#[derive(Debug, Clone, Copy, PartialEq, Eq)]",
        "pub enum RpcCapabilityTier {",
        "    HostObservedReadonly,",
        "    HostInitiatedGuestQuery,",
        "    GuestCooperative,",
        "    HostControl,",
        "    DevOnly,",
        "}",
        "",
    ]
    for entry in schema["rpc_messages"]:
        lines.append("#[allow(dead_code)]")
        lines.append(f"pub const {entry['name']}: i32 = {int(entry['value'])};")
    for entry in schema["rpc_types"]:
        lines.append("#[allow(dead_code)]")
        lines.append(f"pub const {entry['name']}: i32 = {int(entry['value'])};")
    for entry in schema["rpc_errors"]:
        lines.append("#[allow(dead_code)]")
        lines.append(f"pub const {entry['name']}: i32 = {int(entry['value'])};")
    lines.append(f"pub(crate) const MAX_RPC_STRING_BYTES: usize = {int(bounds['MAX_RPC_STRING_BYTES'])};")
    lines.append(f"pub(crate) const MAX_RPC_ARRAY_BYTES: usize = {int(bounds['MAX_RPC_ARRAY_BYTES'])};")
    lines.append("")
    lines.append("// Method IDs matching shared/Unix/rpc.h (47 retired)")
    for m in sorted(schema["rpc_methods"], key=lambda x: int(x["id"])):
        tier = m["capability_tier"]
        comment = m.get("comment", "")
        lines.append(f"/// [{tier}] {comment}")
        lines.append("#[allow(dead_code)]")
        lines.append(f"pub const {m['short_name']}: i32 = {int(m['id'])};")

    tier_enum = {
        "host_observed_readonly": "RpcCapabilityTier::HostObservedReadonly",
        "host_initiated_guest_query": "RpcCapabilityTier::HostInitiatedGuestQuery",
        "guest_cooperative": "RpcCapabilityTier::GuestCooperative",
        "host_control": "RpcCapabilityTier::HostControl",
        "dev_only": "RpcCapabilityTier::DevOnly",
    }
    lines.append("")
    lines.append("#[allow(dead_code)]")
    lines.append("pub const fn method_capability_tier(method: i32) -> Option<RpcCapabilityTier> {")
    lines.append("    match method {")
    for m in sorted(schema["rpc_methods"], key=lambda x: int(x["id"])):
        lines.append(f"        {m['short_name']} => Some({tier_enum[m['capability_tier']]}),")
    lines.append("        _ => None,")
    lines.append("    }")
    lines.append("}")
    lines.append(RUST_RPC_END)
    return "\n".join(lines)


def render_rust_shm_block(schema: dict[str, Any]) -> str:
    cf = schema["console_frame"]
    lines = [
        RUST_SHM_BEGIN,
        f"pub const CONSOLE_FRAME_VERSION: u64 = {int(cf['version'])};",
        f"pub const CONSOLE_FRAME_MAX_DIMENSION: u32 = {int(cf['max_dimension'])};",
        f"pub const CONSOLE_FRAME_MAX_PIXELS: u64 = {int(cf['max_pixels'])};",
        f"pub const CONSOLE_FRAME_MAX_BYTES: usize = {int(cf['max_bytes'])};",
        "",
        "#[derive(Clone, Copy, Default)]",
        "#[repr(C)]",
        "pub struct Header {",
    ]
    for field in cf["header_fields"]:
        lines.append(f"    pub {field}: u64,")
    lines.append("}")
    lines.append(RUST_SHM_END)
    return "\n".join(lines)


def render_python_schema_module(schema: dict[str, Any]) -> str:
    bounds = schema["framing_bounds"]
    cf = schema["console_frame"]
    methods = sorted(schema["rpc_methods"], key=lambda m: int(m["id"]))

    lines = [
        '"""Generated RPC and SHM wire constants from tools/rpc_schema.json.',
        "",
        "DO NOT EDIT BY HAND. Run ``python3 tools/rpc_schema_gen.py`` to regenerate.",
        '"""',
        "from __future__ import annotations",
        "",
        "import struct",
        "",
        "SCHEMA_VERSION = 1",
        "",
    ]
    for entry in schema["rpc_errors"]:
        lines.append(f"{entry['name']} = {int(entry['value'])}")
    lines.append("")
    for entry in schema["rpc_messages"]:
        lines.append(f"{entry['name']} = {int(entry['value'])}")
    lines.append("")
    for entry in schema["rpc_types"]:
        lines.append(f"{entry['name']} = {int(entry['value'])}")
    lines.append("")
    lines.append(f"MAX_RPC_STRING_BYTES = {int(bounds['MAX_RPC_STRING_BYTES'])}")
    lines.append(f"MAX_RPC_ARRAY_BYTES = {int(bounds['MAX_RPC_ARRAY_BYTES'])}")
    lines.append("MAX_STRING_REPLY_BYTES = MAX_RPC_STRING_BYTES")
    lines.append("")
    for m in methods:
        lines.append(f"{m['short_name']} = {int(m['id'])}")
    lines.append("RPC_METHOD_UI_SNAPSHOT = METHOD_UI_SNAPSHOT")
    lines.append("")
    lines.append(f"CONSOLE_FRAME_VERSION = {int(cf['version'])}")
    lines.append(f"CONSOLE_FRAME_MAX_DIMENSION = {int(cf['max_dimension'])}")
    lines.append(f"CONSOLE_FRAME_MAX_PIXELS = {int(cf['max_pixels'])}")
    lines.append(f"CONSOLE_FRAME_MAX_BYTES = {int(cf['max_bytes'])}")
    lines.append(f"CONSOLE_FRAME_HEADER_FIELDS = {tuple(cf['header_fields'])!r}")
    lines.append(f"CONSOLE_FRAME_HEADER_STRUCT = struct.Struct({cf['header_struct_format']!r})")
    lines.append("CONSOLE_FRAME_HEADER_SIZE = CONSOLE_FRAME_HEADER_STRUCT.size")
    lines.append("")
    lines.append("CAPABILITY_TIERS: dict[str, str] = {")
    for k, v in schema["capability_tiers"].items():
        lines.append(f"    {k!r}: {v!r},")
    lines.append("}")
    lines.append("")
    lines.append("RPC_METHOD_TIERS: dict[int, str] = {")
    for m in methods:
        lines.append(f"    {m['short_name']}: {m['capability_tier']!r},")
    lines.append("}")
    lines.append("")
    lines.append("RPC_READ_METHOD_SPECS: dict[int, dict[str, object]] = {")
    for m in methods:
        if not m.get("in_scope_read"):
            continue
        spec: dict[str, object] = {
            "id": int(m["id"]),
            "c_name": m["c_name"],
            "short_name": m["short_name"],
            "tier": m["capability_tier"],
            "refusal_meaning": m.get("refusal_meaning", ""),
            "timeout_meaning": m.get("timeout_meaning", ""),
        }
        if "option_tiers" in m:
            spec["option_tiers"] = m["option_tiers"]
        lines.append(f"    {m['short_name']}: {spec!r},")
    lines.append("}")
    lines.append("")
    return "\n".join(lines)


def replace_marked_block(text: str, begin_marker: str, end_marker: str, new_block: str, label: str) -> str:
    start = text.find(begin_marker)
    if start < 0:
        raise ValueError(f"{label}: missing marker {begin_marker!r}")
    end = text.find(end_marker, start)
    if end < 0:
        raise ValueError(f"{label}: missing marker {end_marker!r}")
    end += len(end_marker)
    return text[:start] + new_block + text[end:]


def compute_targets(root: Path, schema: dict[str, Any]) -> dict[Path, str]:
    rpc_h_path = root / "SheepShaver" / "src" / "Unix" / "rpc.h"
    console_h_path = root / "SheepShaver" / "src" / "include" / "console_frame.h"
    py_schema_path = root / "SheepShaver" / "e2e" / "sse2e" / "_rpc_schema.py"
    rs_rpc_path = root / "SheepStation" / "src-tauri" / "src" / "rpc_client.rs"
    rs_shm_path = root / "SheepStation" / "src-tauri" / "src" / "console_frame.rs"

    rs_rpc_updated = replace_marked_block(
        rs_rpc_path.read_text(encoding="utf-8"),
        RUST_RPC_BEGIN,
        RUST_RPC_END,
        render_rust_rpc_block(schema),
        str(rs_rpc_path),
    )
    rs_shm_updated = replace_marked_block(
        rs_shm_path.read_text(encoding="utf-8"),
        RUST_SHM_BEGIN,
        RUST_SHM_END,
        render_rust_shm_block(schema),
        str(rs_shm_path),
    )

    return {
        rpc_h_path: render_rpc_h(schema),
        console_h_path: render_console_frame_h(schema),
        py_schema_path: render_python_schema_module(schema),
        rs_rpc_path: rs_rpc_updated,
        rs_shm_path: rs_shm_updated,
    }


def check_or_write(root: Path, schema_path: Path, *, check_only: bool) -> list[Path]:
    schema = load_schema(schema_path)
    targets = compute_targets(root, schema)
    drifted: list[Path] = []
    for path, expected in targets.items():
        current = path.read_text(encoding="utf-8") if path.exists() else None
        if current != expected:
            drifted.append(path)
            if not check_only:
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(expected, encoding="utf-8")
    return drifted


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Exit nonzero if any target drifts from schema.")
    parser.add_argument("--root", type=Path, default=REPO_ROOT, help="Repository root override.")
    parser.add_argument("--schema", type=Path, default=None, help="Schema JSON override.")
    args = parser.parse_args(argv)

    root = args.root.resolve()
    schema_path = (args.schema or (root / "tools" / "rpc_schema.json")).resolve()
    drifted = check_or_write(root, schema_path, check_only=args.check)
    if args.check:
        if drifted:
            for path in drifted:
                print(f"DRIFT: {path}", file=sys.stderr)
            return 1
        print("rpc_schema_gen: OK (zero drift)")
        return 0
    for path in drifted:
        print(f"UPDATED: {path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
