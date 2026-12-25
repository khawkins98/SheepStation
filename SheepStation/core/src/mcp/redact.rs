//! Host filesystem path redaction and opaque ID mapping (#160 D1 §4).
//!
//! No host filesystem path (`/Users/...`, `/tmp/...`, `/var/...`, `/Volumes/...`) may ever
//! cross the MCP boundary in tool outputs or error strings.

use serde_json::{json, Value};
use sha2::{Digest, Sha256};

fn opaque_id(prefix: &str, raw_path: &str) -> String {
    let mut hasher = Sha256::new();
    hasher.update(raw_path.as_bytes());
    let digest = hasher.finalize();
    let hex: String = digest.iter().take(6).map(|b| format!("{b:02x}")).collect();
    format!("{prefix}_{hex}")
}

fn logical_label(label: Option<&str>, default_label: &str) -> String {
    if let Some(lbl) = label.map(str::trim).filter(|s| !s.is_empty()) {
        if !looks_like_host_path(lbl) {
            return lbl.to_string();
        }
    }
    default_label.to_string()
}

pub fn looks_like_host_path(s: &str) -> bool {
    let trimmed = s.trim();
    trimmed.starts_with('/')
        || trimmed.starts_with("~/")
        || (trimmed.len() >= 3
            && trimmed.as_bytes()[0].is_ascii_alphabetic()
            && trimmed.as_bytes()[1] == b':'
            && (trimmed.as_bytes()[2] == b'\\' || trimmed.as_bytes()[2] == b'/'))
}

/// Host directory roots treated as the start of a path whatever precedes them.
const HOST_ROOTS: &[&str] = &[
    "/Users/",
    "/home/",
    "~/",
    "/Volumes/",
    "/private/",
    "/var/",
    "/tmp/",
    "/Applications/",
    "/Library/",
];

/// True when byte `at` sits in the path of a URL whose scheme is not `file`, as in
/// `https://example.com/Users/guide/page.html`. Such a path names something on another
/// machine, and rewriting it would corrupt links shown in the guest. Decided per
/// whitespace-separated token, so a real host path later in the same message is still
/// redacted. `file://` URLs name host files and are not exempt.
fn inside_remote_url(input: &str, at: usize) -> bool {
    let token = input[..at]
        .rsplit(|c: char| c.is_whitespace() || matches!(c, '"' | '\'' | '(' | '[' | '<' | ',' | ';'))
        .next()
        .unwrap_or_default();
    starts_remote_url(token)
}

fn starts_remote_url(token: &str) -> bool {
    let Some(scheme_end) = token.find("://") else {
        return false;
    };
    let scheme = &token[..scheme_end];
    !scheme.is_empty()
        && scheme.bytes().all(|b| b.is_ascii_alphanumeric() || matches!(b, b'+' | b'-' | b'.'))
        && !scheme.eq_ignore_ascii_case("file")
}

/// Scrub host paths embedded in OS/IO error strings or free-form messages.
pub fn scrub_host_paths(input: &str) -> String {
    let mut out = String::with_capacity(input.len());
    let bytes = input.as_bytes();
    let mut i = 0usize;
    while i < bytes.len() {
        let ch = bytes[i];
        // A `file://` URL puts a slash before the path's own leading slash, and the usual
        // host roots are recognised after any byte: the predecessor list below is a
        // heuristic for arbitrary paths and must not be the only thing guarding a home
        // directory name.
        let prefix = &input[..i];
        let before_path = prefix.strip_suffix("file://").unwrap_or(prefix);
        let after_space = prefix.ends_with(char::is_whitespace);
        let at_host_root = matches!(ch, b'/' | b'~')
            && !inside_remote_url(input, i)
            && HOST_ROOTS
                .iter()
                .any(|root| bytes[i..].starts_with(root.as_bytes()));
        let starts_unix_path = ch == b'/'
            && (i == 0
                || after_space
                || before_path.len() != prefix.len()
                || at_host_root
                || matches!(
                    bytes[i - 1],
                    b'"'
                        | b'\''
                        | b'('
                        | b'['
                        | b':'
                        | b'='
                        | b'<'
                        | b'>'
                        | b'`'
                        | b'{'
                        | b'|'
                ))
            && bytes.get(i + 1).is_some_and(|next| {
                !next.is_ascii() || next.is_ascii_alphanumeric() || matches!(*next, b'.' | b'_' | b'-')
            });
        let starts_win_path = ch.is_ascii_alphabetic()
            && (i == 0
                || after_space
                || matches!(bytes[i - 1], b'"' | b'\'' | b'(' | b'[' | b'='))
            && bytes.get(i + 1) == Some(&b':')
            && matches!(bytes.get(i + 2), Some(b'\\' | b'/'));
        if at_host_root || starts_unix_path || starts_win_path {
            // Quotes supply a stronger boundary than punctuation inside a filename.
            let quote = before_path
                .as_bytes()
                .last()
                .copied()
                .filter(|c| matches!(c, b'"' | b'\''));
            let mut j = i + if starts_win_path { 3 } else { 1 };
            // A single quote can also be part of a name (James' Notes).
            // Prefer over-redacting ambiguous prose to exposing a suffix.
            let closing_quote = quote.and_then(|q| {
                let line = input[j..].split(['\n', '\r']).next()?;
                let end = if q == b'\'' { line.rfind('\'') } else { line.find('"') };
                end.map(|offset| j + offset)
            });
            loop {
                while j < bytes.len() && !matches!(bytes[j], b'\n' | b'\r') {
                    if quote.is_some() {
                        if Some(j) == closing_quote {
                            break;
                        }
                    } else if matches!(bytes[j], b' ' | b'\t' | b'"')
                        // Even "; " can be inside a host filename. Sacrifice
                        // ambiguous prose, but keep a distinct remote URL.
                        || (matches!(bytes[j], b';' | b',')
                            && starts_remote_url(input[j + 1..].trim_start()))
                        || (!at_host_root && matches!(bytes[j], b'\'' | b')' | b']' | b',' | b';'))
                    {
                        break;
                    }
                    j += 1;
                }
                // A space alone cannot distinguish prose from the rest of an
                // extensionless filename. Prefer hiding ambiguous words until a
                // delimiter, an error suffix (": "), or a separate remote URL.
                if bytes.get(j) != Some(&b' ') || bytes[j - 1] == b':' {
                    break;
                }
                let next = input[j + 1..]
                    .split(|c: char| c.is_whitespace())
                    .next()
                    .unwrap_or_default();
                let os_error_suffix = input[j..]
                    .strip_prefix(" (os error ")
                    .and_then(|tail| tail.strip_suffix(')'))
                    .is_some_and(|code| code.parse::<i32>().is_ok());
                if starts_remote_url(next) || os_error_suffix {
                    break;
                }
                j += 1;
            }
            out.push_str("<redacted-path>");
            i = j;
            continue;
        }
        let ch_str = input[i..].chars().next().unwrap();
        out.push(ch_str);
        i += ch_str.len_utf8();
    }
    out
}

/// Sanitize `RPC_METHOD_VOLUME_LIST` JSON by stripping host disk paths and emitting opaque IDs.
pub fn sanitize_volume_list(raw: &Value) -> Value {
    let driver_open = raw
        .get("driver_open")
        .and_then(|v| v.as_bool())
        .unwrap_or(false);
    let refnum = raw.get("refnum").and_then(|v| v.as_i64()).unwrap_or(0);
    let volumes = raw
        .get("volumes")
        .and_then(|v| v.as_array())
        .map(|items| {
            items
                .iter()
                .enumerate()
                .map(|(idx, item)| {
                    let path = item.get("path").and_then(|v| v.as_str()).unwrap_or("");
                    let volume_name = item
                        .get("volume_name")
                        .and_then(|v| v.as_str())
                        .filter(|s| !s.is_empty());
                    let label = logical_label(
                        volume_name,
                        &format!("Volume {}", idx + 1),
                    );
                    let volume_id = if path.is_empty() {
                        format!("vol_{idx}")
                    } else {
                        opaque_id("vol", path)
                    };
                    json!({
                        "volume_id": volume_id,
                        "label": label,
                        "drive": item.get("drive").and_then(|v| v.as_i64()).unwrap_or(0),
                        "read_only": item.get("read_only").and_then(|v| v.as_bool()).unwrap_or(false),
                        "installed": item.get("installed").and_then(|v| v.as_bool()).unwrap_or(false),
                        "host_window": item.get("host_window").and_then(|v| v.as_bool()).unwrap_or(false),
                        "blocks": item.get("blocks").and_then(|v| v.as_u64()).unwrap_or(0),
                        "mount_state": item.get("mount_state").and_then(|v| v.as_str()).unwrap_or("cannot-measure"),
                    })
                })
                .collect::<Vec<_>>()
        })
        .unwrap_or_default();

    json!({
        "tier": "host-observed",
        "driver_open": driver_open,
        "refnum": refnum,
        "count": volumes.len(),
        "volumes": volumes,
    })
}

/// Sanitize `RPC_METHOD_EXTFS_LIST_ROOTS` JSON by stripping host directory paths.
pub fn sanitize_extfs_roots(raw: &Value) -> Value {
    let mounted = raw
        .get("mounted")
        .and_then(|v| v.as_bool())
        .unwrap_or(false);
    let virtual_root = raw
        .get("virtual_root")
        .and_then(|v| v.as_bool())
        .unwrap_or(false);
    let roots = raw
        .get("roots")
        .and_then(|v| v.as_array())
        .map(|items| {
            items
                .iter()
                .enumerate()
                .map(|(idx, item)| {
                    let path = item.get("path").and_then(|v| v.as_str()).unwrap_or("");
                    let name = logical_label(
                        item.get("name").and_then(|v| v.as_str()),
                        &format!("Share {}", idx + 1),
                    );
                    let root_id = if path.is_empty() {
                        format!("root_{idx}")
                    } else {
                        opaque_id("root", path)
                    };
                    json!({
                        "root_id": root_id,
                        "cnid": item.get("cnid").and_then(|v| v.as_u64()).unwrap_or(0),
                        "name": name,
                        "read_only": item.get("read_only").and_then(|v| v.as_bool()).unwrap_or(false),
                        "open_handles": item.get("open_handles").and_then(|v| v.as_i64()).unwrap_or(0),
                    })
                })
                .collect::<Vec<_>>()
        })
        .unwrap_or_default();

    json!({
        "tier": "host-observed",
        "mounted": mounted,
        "virtual_root": virtual_root,
        "roots": roots,
    })
}

/// Sanitize `save_snapshot` reply so host snapshot directory paths are omitted.
pub fn sanitize_save_snapshot(
    snapshot_uuid: &str,
    snapshot_digest: &str,
    created_unix_ms: u64,
) -> Value {
    json!({
        "ok": true,
        "tier": "host-control",
        "snapshot_uuid": snapshot_uuid,
        "snapshot_digest": snapshot_digest,
        "created_unix_ms": created_unix_ms,
    })
}

/// Recursively scrub host filesystem paths from arbitrary JSON replies (e.g., C2 guest-agent
/// results) while preserving Mac OS 9 volume/window names and HFS paths.
pub fn sanitize_json_value(val: &Value) -> Value {
    match val {
        Value::String(s) => Value::String(scrub_host_paths(s)),
        Value::Array(items) => Value::Array(items.iter().map(sanitize_json_value).collect()),
        Value::Object(map) => {
            let mut out = serde_json::Map::with_capacity(map.len());
            for (k, v) in map {
                out.insert(k.clone(), sanitize_json_value(v));
            }
            Value::Object(out)
        }
        other => other.clone(),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn volume_list_redacts_all_host_paths() {
        let raw = json!({
            "driver_open": true,
            "refnum": -96,
            "volumes": [
                {
                    "path": "/Users/alice/Library/Application Support/SheepStation/VMs/mac1/work.dsk",
                    "drive": 3,
                    "read_only": false,
                    "installed": true,
                    "host_window": false,
                    "blocks": 4096,
                    "mount_state": "mounted",
                    "volume_name": "Work"
                }
            ]
        });
        let sanitized = sanitize_volume_list(&raw);
        let serialized = sanitized.to_string();
        assert!(!serialized.contains("/Users/alice"));
        assert!(!serialized.contains("work.dsk"));
        assert_eq!(sanitized["volumes"][0]["label"], "Work");
        assert!(sanitized["volumes"][0]["volume_id"]
            .as_str()
            .unwrap()
            .starts_with("vol_"));
    }

    #[test]
    fn extfs_roots_redacts_primary_and_root_paths() {
        let raw = json!({
            "mounted": true,
            "virtual_root": true,
            "primary": "/Users/alice/Shared",
            "roots": [
                {
                    "cnid": 42,
                    "name": "Projects",
                    "path": "/Users/alice/Documents/SecretProjects",
                    "read_only": true,
                    "open_handles": 1
                }
            ]
        });
        let sanitized = sanitize_extfs_roots(&raw);
        let serialized = sanitized.to_string();
        assert!(!serialized.contains("/Users/alice"));
        assert!(!serialized.contains("SecretProjects"));
        assert!(!serialized.contains("primary"));
        assert_eq!(sanitized["roots"][0]["name"], "Projects");
        assert_eq!(sanitized["roots"][0]["cnid"], 42);
        assert_eq!(sanitized["roots"][0]["read_only"], true);
    }

    #[test]
    fn scrub_semicolons_and_apostrophes_inside_leaf_names() {
        for path in ["/Users/alice/Case;Private.dsk", "/Users/alice/Case; Private.dsk"] {
            assert_eq!(scrub_host_paths(path), "<redacted-path>");
            for sep in [";", "; ", ", ", " "] {
                let url = "https://example.org/Users/guide";
                assert_eq!(
                    scrub_host_paths(&format!("{path}{sep}{url}")),
                    format!("<redacted-path>{sep}{url}"),
                );
            }
        }
        for path in ["Alice's Tax, 2026/x.dsk", "James' Private.dsk", "A'B'C.dsk"] {
            assert_eq!(
                scrub_host_paths(&format!("open '/Users/alice/{path}': denied")),
                "open '<redacted-path>': denied",
            );
        }
    }

    #[test]
    fn scrub_home_paths_with_punctuation_and_adjacent_urls() {
        for root in ["~/", "/home/alice/", "/Users/alice/"] {
            for sep in [",", ";"] {
                let url = "https://example.org/Users/guide";
                let msg = format!("{url}{sep}{root}Alice's Tax, 2026)]/secret.dsk");
                assert_eq!(scrub_host_paths(&msg), format!("{url}{sep}<redacted-path>"));
            }
        }
    }

    #[test]
    fn scrub_host_paths_covers_spaced_segments_and_file_urls() {
        let spaced = scrub_host_paths("open failed: /Users/ken/My Old Macs/disk.img");
        assert_eq!(spaced, "open failed: <redacted-path>");
        let url = scrub_host_paths("cannot load file:///Users/ken/x.img now");
        assert!(!url.contains("Users") && !url.contains("ken"), "{url}");
        let other_root = scrub_host_paths("see file:///home/ken/x.img");
        assert!(!other_root.contains("ken"), "{other_root}");
        for lead in ["<", "`", "{", "|", ">"] {
            let out = scrub_host_paths(&format!("at {lead}/opt/ken/secret.img"));
            assert!(!out.contains("ken"), "{out}");
        }
        let glued = scrub_host_paths("x/Users/ken/a.img");
        assert!(!glued.contains("ken"), "{glued}");
        // A message after the path survives: the ':' closes the path.
        assert_eq!(
            scrub_host_paths("/Users/ken/a.img: No such file or directory in a/b"),
            "<redacted-path> No such file or directory in a/b"
        );
        // Text without a path is untouched.
        assert_eq!(scrub_host_paths("read/write error on Mac HD"), "read/write error on Mac HD");
    }

    #[test]
    fn scrub_host_paths_hides_spaced_leaf_names() {
        for path in [
            "/Users/alice/My  Old Macs/Work Disk 1.dsk",
            "/tmp/one two three four five six seven",
            "/Volumes/旅行/夏の 写真 📷.png",
            "/旅行/夏の 写真 📷.png",
            r"C:\Users\Alice\My Work Disk.img",
        ] {
            assert_eq!(scrub_host_paths(path), "<redacted-path>");
        }
        assert_eq!(
            scrub_host_paths("open '/tmp/My File': permission denied"),
            "open '<redacted-path>': permission denied"
        );
        assert_eq!(
            scrub_host_paths("file:///Users/alice/Work Disk: No such file or directory"),
            "file://<redacted-path> No such file or directory"
        );
        assert_eq!(
            scrub_host_paths(r#"open "/tmp/Alice's list, part 2" (os error 2)"#),
            r#"open "<redacted-path>" (os error 2)"#
        );
        assert_eq!(
            scrub_host_paths("open /tmp/Staff Notes (os error 2)"),
            "open <redacted-path> (os error 2)"
        );
        assert_eq!(
            scrub_host_paths(r#"open "file:///tmp/Staff, Private Notes": missing"#),
            r#"open "file://<redacted-path>": missing"#
        );
        for path in ["/旅行/Private Notes", r"C:\旅行\Private Notes"] {
            assert_eq!(
                scrub_host_paths(&format!("open\u{a0}{path}")),
                "open\u{a0}<redacted-path>"
            );
        }
        // Deliberately redact prose after a semicolon too. It can be a filename suffix.
        assert_eq!(
            scrub_host_paths("read /tmp/Staff Notes failed; try later"),
            "read <redacted-path>"
        );
        assert_eq!(
            scrub_host_paths("/tmp/Work Disk https://example.com/Users/guide"),
            "<redacted-path> https://example.com/Users/guide"
        );
        assert_eq!(
            scrub_host_paths("see\u{a0}https://example.com/Users/guide"),
            "see\u{a0}https://example.com/Users/guide"
        );
    }

    #[test]
    fn scrub_host_paths_leaves_remote_urls_and_guest_paths_alone() {
        for keep in [
            "see https://example.com/Users/guide/page.html for help",
            "see http://example.com/tmp/file.zip",
            "ftp://mirror.example.org/Applications/old.sit",
            "smb://server/Users/ken/share",
            "Macintosh HD:Users:ken:Documents:Read Me",
        ] {
            assert_eq!(scrub_host_paths(keep), keep);
        }
        // file:// URLs name host files and stay redacted.
        let file_url = scrub_host_paths("file:///Users/ken/x.img");
        assert!(!file_url.contains("ken"), "{file_url}");
        let after_url = scrub_host_paths("https://example.com/a then /Users/ken/x.img");
        assert!(after_url.starts_with("https://example.com/a then "), "{after_url}");
        assert!(!after_url.contains("ken"), "{after_url}");
    }

    #[test]
    fn scrub_host_paths_removes_socket_and_home_paths() {
        let msg = "RPC connect failed: No such file or directory at /Users/bob/Library/Application Support/SheepStation/mcp/mcp.sock";
        let scrubbed = scrub_host_paths(msg);
        assert!(!scrubbed.contains("/Users/bob"));
        assert!(!scrubbed.contains("mcp.sock"));
        assert!(scrubbed.contains("<redacted-path>"));
    }

    #[test]
    fn sanitize_json_value_scrubs_host_paths_and_preserves_mac_names() {
        let val = json!({
            "windows": [
                { "index": 1, "name": "Macintosh HD", "visible": true },
                { "index": 2, "name": "/Users/alice/Documents/Secret", "visible": true }
            ],
            "note": "Failed near /tmp/slot0/rpc_socket"
        });
        let clean = sanitize_json_value(&val);
        assert_eq!(clean["windows"][0]["name"], "Macintosh HD");
        let serialized = clean.to_string();
        assert!(!serialized.contains("/Users/alice"));
        assert!(!serialized.contains("/tmp/slot0"));
        assert!(serialized.contains("<redacted-path>"));
    }

    #[test]
    fn missing_or_path_like_labels_fall_back_to_default_without_leaking_host_basename() {
        let vol_raw = json!({
            "driver_open": true,
            "refnum": -96,
            "volumes": [
                { "path": "/Users/alice/Private/secret-taxes-2026.dsk", "drive": 1 },
                { "path": "C:\\Users\\alice\\top-secret.dsk", "volume_name": "/Users/alice/foo", "drive": 2 }
            ]
        });
        let vol_sanitized = sanitize_volume_list(&vol_raw);
        let vol_text = vol_sanitized.to_string();
        assert!(!vol_text.contains("secret-taxes-2026.dsk"));
        assert!(!vol_text.contains("top-secret.dsk"));
        assert!(!vol_text.contains("alice"));
        assert_eq!(vol_sanitized["volumes"][0]["label"], "Volume 1");
        assert_eq!(vol_sanitized["volumes"][1]["label"], "Volume 2");

        let extfs_raw = json!({
            "mounted": true,
            "virtual_root": false,
            "roots": [
                { "cnid": 10, "path": "/Users/alice/ConfidentialFolder" },
                { "cnid": 11, "name": "/Users/alice/AnotherSecret", "path": "/Users/alice/Secret2" }
            ]
        });
        let extfs_sanitized = sanitize_extfs_roots(&extfs_raw);
        let extfs_text = extfs_sanitized.to_string();
        assert!(!extfs_text.contains("ConfidentialFolder"));
        assert!(!extfs_text.contains("AnotherSecret"));
        assert!(!extfs_text.contains("Secret2"));
        assert_eq!(extfs_sanitized["roots"][0]["name"], "Share 1");
        assert_eq!(extfs_sanitized["roots"][1]["name"], "Share 2");
    }
}
