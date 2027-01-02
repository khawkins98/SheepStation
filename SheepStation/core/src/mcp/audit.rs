//! Persistent JSONL audit log for MCP tool calls and refusals (#160 D1 §8).

use super::waits;
use crate::mcp::redact::scrub_host_paths_bounded;
use serde::{Deserialize, Serialize};
use serde_json::Value;
use std::fs::{self, OpenOptions};
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::sync::Mutex;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

pub const AUDIT_FILE_NAME: &str = "audit.jsonl";
pub const AUDIT_ARCHIVE_NAME: &str = "audit.1.jsonl";
pub const MAX_AUDIT_FILE_BYTES: u64 = 10 * 1024 * 1024;
pub const AUDIT_RETENTION_DAYS: u64 = 30;
pub const MAX_ARGS_SUMMARY_BYTES: usize = 256;
/// A Mac's id is its bundle's file name, which the filesystem limits to 255 bytes, so a real id
/// is never cut and still matches the per-Mac filter.
const MAX_NAME_BYTES: usize = 256;
const MAX_LABEL_BYTES: usize = 64;
/// Object members summarised per level. The summary itself keeps only 256 bytes.
const MAX_ARGS_MEMBERS: usize = 32;

#[derive(Debug, Clone, Serialize, Deserialize, PartialEq, Eq)]
pub struct AuditRecord {
    pub seq: u64,
    pub timestamp_utc: String,
    pub client_id: String,
    pub client_name: String,
    pub vm_id: String,
    pub vm_name: String,
    pub tool: String,
    pub tier: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub capability: Option<String>,
    pub args_summary: String,
    pub outcome: String,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub reason: Option<String>,
    pub duration_ms: u64,
}

#[derive(Debug, Clone, Default)]
pub struct AuditQuery {
    pub client_id: Option<String>,
    pub vm_id: Option<String>,
    pub limit: Option<usize>,
}

struct AuditInner {
    next_seq: u64,
    dir: PathBuf,
    max_file_bytes: u64,
}

pub struct AuditSink {
    inner: Mutex<AuditInner>,
}

impl AuditSink {
    pub fn open(dir: &Path) -> Result<Self, String> {
        Self::open_with_max_bytes(dir, MAX_AUDIT_FILE_BYTES)
    }

    pub fn open_with_max_bytes(dir: &Path, max_file_bytes: u64) -> Result<Self, String> {
        ensure_private_dir(dir)?;
        let sink = Self {
            inner: Mutex::new(AuditInner {
                next_seq: 1,
                dir: dir.to_path_buf(),
                max_file_bytes: max_file_bytes.max(1024),
            }),
        };
        sink.prune_expired_on_startup()?;
        Ok(sink)
    }

    pub fn prune_expired_on_startup(&self) -> Result<(), String> {
        let mut guard = self
            .inner
            .lock()
            .map_err(|_| "Audit sink lock poisoned".to_string())?;
        let cutoff_ms = now_unix_ms().saturating_sub(AUDIT_RETENTION_DAYS * 86_400 * 1000);
        let mut max_seq = 0u64;
        for name in [AUDIT_ARCHIVE_NAME, AUDIT_FILE_NAME] {
            let path = guard.dir.join(name);
            if !path.exists() {
                continue;
            }
            let records = read_jsonl_records(&path);
            let kept: Vec<AuditRecord> = records
                .into_iter()
                .filter(|r| {
                    max_seq = max_seq.max(r.seq);
                    parse_utc_to_unix_ms(&r.timestamp_utc).is_none_or(|ts| ts >= cutoff_ms)
                })
                .collect();
            write_jsonl_records_atomic(&path, &kept)?;
        }
        guard.next_seq = max_seq + 1;
        Ok(())
    }

    pub fn record(
        &self,
        client_id: &str,
        client_name: &str,
        vm_id: &str,
        vm_name: &str,
        tool: &str,
        tier: &str,
        capability: Option<&str>,
        args_summary: String,
        outcome: &str,
        reason: Option<&str>,
        duration_ms: u64,
    ) -> Result<AuditRecord, String> {
        let mut guard = self
            .inner
            .lock()
            .map_err(|_| "Audit sink lock poisoned".to_string())?;
        let seq = guard.next_seq;
        guard.next_seq += 1;

        let entry = AuditRecord {
            seq,
            timestamp_utc: format_utc_now(),
            client_id: bounded_field(client_id, MAX_NAME_BYTES),
            client_name: bounded_field(client_name, MAX_NAME_BYTES),
            vm_id: bounded_field(vm_id, MAX_NAME_BYTES),
            vm_name: bounded_field(vm_name, MAX_NAME_BYTES),
            tool: bounded_field(tool, MAX_LABEL_BYTES),
            tier: bounded_field(tier, MAX_LABEL_BYTES),
            capability: capability.map(|c| bounded_field(c, MAX_LABEL_BYTES)),
            args_summary: bounded_field(&args_summary, MAX_ARGS_SUMMARY_BYTES),
            outcome: bounded_field(outcome, MAX_LABEL_BYTES),
            reason: reason.map(|r| bounded_field(r, MAX_NAME_BYTES)),
            duration_ms,
        };

        let active_path = guard.dir.join(AUDIT_FILE_NAME);
        let serialized = serde_json::to_string(&entry).map_err(|e| e.to_string())?;
        let line_len = serialized.len() as u64 + 1;
        let current_len = fs::symlink_metadata(&active_path)
            .map(|m| m.len())
            .unwrap_or(0);
        if current_len.saturating_add(line_len) > guard.max_file_bytes && current_len > 0 {
            let archive_path = guard.dir.join(AUDIT_ARCHIVE_NAME);
            let _ = fs::remove_file(&archive_path);
            let _ = fs::rename(&active_path, &archive_path);
        }

        let mut file = open_private_append(&active_path)?;
        writeln!(file, "{serialized}").map_err(|e| format!("Audit write failed: {e}"))?;
        file.flush()
            .map_err(|e| format!("Audit flush failed: {e}"))?;
        Ok(entry)
    }

    pub fn query(&self, filter: &AuditQuery) -> Result<Vec<AuditRecord>, String> {
        let guard = self
            .inner
            .lock()
            .map_err(|_| "Audit sink lock poisoned".to_string())?;
        let mut records = Vec::new();
        for name in [AUDIT_ARCHIVE_NAME, AUDIT_FILE_NAME] {
            let path = guard.dir.join(name);
            if path.exists() {
                records.extend(read_jsonl_records(&path));
            }
        }
        let mut filtered: Vec<AuditRecord> = records
            .into_iter()
            .filter(|r| {
                filter
                    .client_id
                    .as_deref()
                    .is_none_or(|cid| cid.is_empty() || r.client_id == cid)
                    && filter
                        .vm_id
                        .as_deref()
                        .is_none_or(|vid| vid.is_empty() || r.vm_id == vid)
            })
            .collect();
        filtered.reverse();
        if let Some(limit) = filter.limit {
            filtered.truncate(limit);
        }
        Ok(filtered)
    }

    pub fn clear(&self) -> Result<(), String> {
        let guard = self
            .inner
            .lock()
            .map_err(|_| "Audit sink lock poisoned".to_string())?;
        for name in [AUDIT_FILE_NAME, AUDIT_ARCHIVE_NAME] {
            let path = guard.dir.join(name);
            if path.exists() {
                fs::remove_file(&path)
                    .map_err(|e| format!("Failed to clear audit log: {e}"))?;
            }
        }
        Ok(())
    }

    pub fn export_lines(&self, filter: &AuditQuery) -> Result<Vec<String>, String> {
        let mut records = self.query(filter)?;
        records.reverse();
        Ok(records
            .into_iter()
            .map(|r| {
                let reason = r.reason.as_deref().unwrap_or("-");
                format!(
                    "[#{}] {} | client={} ({}) | mac={} ({}) | tool={} | tier={} | cap={} | outcome={} | reason={} | {}ms | args={}",
                    r.seq,
                    r.timestamp_utc,
                    r.client_name,
                    r.client_id,
                    r.vm_name,
                    r.vm_id,
                    r.tool,
                    r.tier,
                    r.capability.as_deref().unwrap_or("-"),
                    r.outcome,
                    reason,
                    r.duration_ms,
                    r.args_summary
                )
            })
            .collect())
    }
}

/// Bound and scrub one recorded field. Clients choose tool names and Mac ids freely, so an
/// unbounded field would let a few refused calls rotate the whole log away, and a control
/// character would let one forge extra lines in the text export.
fn bounded_field(value: &str, max_bytes: usize) -> String {
    scrub_host_paths_bounded(value, max_bytes)
        .chars()
        .map(|c| if c.is_control() { ' ' } else { c })
        .collect()
}

/// Whether an argument can carry keystrokes. Matched loosely, because a refused call is logged
/// too and a client's misspelt parameter holds the same secret.
fn holds_typed_input(lowercase_name: &str) -> bool {
    ["key", "text", "char"]
        .iter()
        .any(|part| lowercase_name.contains(part))
}

/// Whether an argument can carry a script or file content. No tool takes one yet; matched loosely
/// for the same reason as typed input. `since` is a capture's signature, and the pixels of a tiny
/// region could be guessed from it.
fn holds_content(lowercase_name: &str) -> bool {
    lowercase_name == "since"
        || ["script", "source", "content", "data", "body"]
            .iter()
            .any(|part| lowercase_name.contains(part))
}

/// Summarize the arguments of a tool call. `known_tool` is `None` for a name we do not have.
///
/// A client that gets a typing tool's shape wrong still sends the text, under any name or none.
/// Those tools, and names that may be a misspelling of one, therefore log an allowlist only.
pub fn summarize_tool_args(known_tool: Option<&str>, args: &Value) -> String {
    let Value::Object(map) = args else {
        return "<redacted: not an object>".to_string();
    };
    if known_tool == Some("agent_run_script") {
        let mut kept = serde_json::Map::new();
        if let Some(vm_id @ Value::String(_)) = map.get("vm_id") {
            kept.insert("vm_id".to_string(), redact_value(vm_id, 0));
        }
        if let Some(timeout_ms) = map.get("timeout_ms").filter(|v| v.is_u64()) {
            kept.insert("timeout_ms".to_string(), timeout_ms.clone());
        }
        if let Some(script) = map.get("script").and_then(Value::as_str) {
            kept.insert("script_bytes".to_string(), serde_json::json!(script.len()));
        }
        // `script_bytes` is a synthetic integer length; bypass `holds_content` (which redacts any
        // field whose name contains "script") while still scrubbing/bounding the JSON output.
        let raw = serde_json::to_string(&Value::Object(kept)).unwrap_or_else(|_| "{}".to_string());
        return scrub_host_paths_bounded(&raw, MAX_ARGS_SUMMARY_BYTES);
    }
    // Names of windows, controls and choices can be private, such as a document's. The log says
    // only that one was given. Menu and item titles stay, being the application's own.
    let shown: Option<&[&str]> = match known_tool {
        Some("held_menu_select") => Some(&["vm_id", "menu_title", "item_title", "verify", "then"]),
        Some("select_popup" | "click_control") => Some(&["vm_id", "verify", "then"]),
        Some("wait_for") => Some(&["vm_id", "condition", "timeout_ms"]),
        // Only what was asked for, never what was read. Whether paths belong here is still open
        // (#353, decision 6); agent_open logs them too.
        Some("agent_read") => Some(&["vm_id", "path", "fork", "offset", "limit", "encoding"]),
        Some("agent_get_script_dictionary") => Some(&["vm_id", "path"]),
        _ => None,
    };
    if let Some(shown) = shown {
        let hidden = [
            "menu_title", "item_title", "submenu_item_title", "choice", "current_value", "title",
            "window_title",
        ];
        // A name can also end up in the wrong argument.
        let well_formed = |key: &str, v: &Value| match key {
            "condition" => v.as_str().is_some_and(|c| waits::condition_names().any(|name| name == c)),
            "timeout_ms" | "offset" | "limit" => v.is_u64(),
            "fork" => matches!(v.as_str(), Some("data" | "resource")),
            "encoding" => v == "base64",
            "verify" => v.is_boolean(),
            "then" => matches!(v.as_str(), Some("none" | "front_state" | "screenshot")),
            _ => v.is_string(),
        };
        let kept = map.iter().filter_map(|(k, v)| match k.as_str() {
            key if shown.contains(&key) && well_formed(key, v) => Some((k.clone(), v.clone())),
            key if hidden.contains(&key)
                && !matches!(known_tool, Some("agent_read" | "agent_get_script_dictionary")) =>
            {
                Some((k.clone(), "<redacted>".into()))
            }
            // Perhaps a misspelt one of these.
            _ => None,
        });
        return summarize_args(&Value::Object(kept.collect()));
    }
    if !matches!(known_tool, None | Some("type_text" | "input_key")) {
        let mut filtered: Option<serde_json::Map<String, Value>> = None;
        for (k, v) in map {
            if !k.eq_ignore_ascii_case("then") {
                continue;
            }
            let valid = k == "then"
                && v.as_str()
                    .is_some_and(|s| matches!(s, "none" | "front_state" | "screenshot"));
            if !valid {
                filtered.get_or_insert_with(|| map.clone()).remove(k);
            }
        }
        if let Some(filtered) = filtered {
            return summarize_args(&Value::Object(filtered));
        }
        return summarize_args(args);
    }
    let mut kept = serde_json::Map::new();
    if let Some(vm_id @ Value::String(_)) = map.get("vm_id") {
        kept.insert("vm_id".to_string(), vm_id.clone());
    }
    if let Some(down @ Value::Bool(_)) = map.get("down") {
        kept.insert("down".to_string(), down.clone());
    }
    if let Some(then_val @ Value::String(s)) = map.get("then") {
        if matches!(s.as_str(), "none" | "front_state" | "screenshot") {
            kept.insert("then".to_string(), then_val.clone());
        }
    }
    summarize_args(&Value::Object(kept))
}

pub fn summarize_args(args: &Value) -> String {
    let sanitized = redact_value(args, 0);
    let raw = serde_json::to_string(&sanitized).unwrap_or_else(|_| "{}".to_string());
    scrub_host_paths_bounded(&raw, MAX_ARGS_SUMMARY_BYTES)
}

fn redact_value(val: &Value, depth: usize) -> Value {
    if depth >= 4 {
        return Value::String("...".to_string());
    }
    match val {
        Value::Object(map) => {
            let mut out = serde_json::Map::new();
            for (k, v) in map.iter().take(MAX_ARGS_MEMBERS) {
                let lower = k.to_ascii_lowercase();
                let name = scrub_host_paths_bounded(k, MAX_LABEL_BYTES);
                if lower.contains("token")
                    || lower.contains("secret")
                    || lower.contains("password")
                    || lower.contains("nonce")
                {
                    out.insert(name, Value::String("<redacted>".to_string()));
                } else if lower == "text" || holds_content(&lower) {
                    // Never persist typed guest text (e.g. passwords entered via type_text),
                    // scripts or file content.
                    let summary = match v {
                        Value::String(s) => format!("<redacted {} chars>", s.chars().count()),
                        _ => "<redacted>".to_string(),
                    };
                    out.insert(name, Value::String(summary));
                } else if holds_typed_input(&lower) {
                    // One key per call spells out the same text as type_text.
                    out.insert(name, Value::String("<redacted>".to_string()));
                } else {
                    out.insert(name, redact_value(v, depth + 1));
                }
            }
            Value::Object(out)
        }
        Value::Array(items) => {
            Value::Array(items.iter().take(16).map(|v| redact_value(v, depth + 1)).collect())
        }
        Value::String(s) => {
            Value::String(scrub_host_paths_bounded(s, 128))
        }
        other => other.clone(),
    }
}

pub fn ensure_private_dir(dir: &Path) -> Result<(), String> {
    match fs::symlink_metadata(dir) {
        Ok(meta) => {
            if meta.file_type().is_symlink() || !meta.is_dir() {
                return Err("MCP state directory must be a real directory".to_string());
            }
            #[cfg(unix)]
            {
                use std::os::unix::fs::{MetadataExt, PermissionsExt};
                let euid = unsafe { libc::geteuid() };
                if meta.uid() != euid {
                    return Err("MCP state directory is not owned by the current user".to_string());
                }
                if (meta.permissions().mode() & 0o777) != 0o700 {
                    fs::set_permissions(dir, fs::Permissions::from_mode(0o700))
                        .map_err(|e| format!("Failed to secure MCP directory: {e}"))?;
                }
            }
            Ok(())
        }
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => {
            if let Some(parent) = dir.parent() {
                fs::create_dir_all(parent)
                    .map_err(|err| format!("Failed to create MCP parent directory: {err}"))?;
            }
            let mut builder = fs::DirBuilder::new();
            #[cfg(unix)]
            {
                use std::os::unix::fs::DirBuilderExt;
                builder.mode(0o700);
            }
            match builder.create(dir) {
                Ok(()) => {}
                Err(err) if err.kind() == std::io::ErrorKind::AlreadyExists => {}
                Err(err) => return Err(format!("Failed to create MCP directory: {err}")),
            }
            let meta = fs::symlink_metadata(dir)
                .map_err(|err| format!("Cannot inspect MCP directory: {err}"))?;
            if meta.file_type().is_symlink() || !meta.is_dir() {
                return Err("MCP state directory must be a real directory".to_string());
            }
            Ok(())
        }
        Err(e) => Err(format!("Cannot inspect MCP directory: {e}")),
    }
}

fn open_private_append(path: &Path) -> Result<fs::File, String> {
    if let Ok(meta) = fs::symlink_metadata(path) {
        if meta.file_type().is_symlink() {
            return Err("Refusing symlinked MCP audit log".to_string());
        }
    }
    let mut opts = OpenOptions::new();
    opts.create(true).append(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
    }
    let file = opts
        .open(path)
        .map_err(|e| format!("Failed to open MCP audit log: {e}"))?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let _ = fs::set_permissions(path, fs::Permissions::from_mode(0o600));
    }
    Ok(file)
}

fn read_jsonl_records(path: &Path) -> Vec<AuditRecord> {
    let Ok(meta) = fs::symlink_metadata(path) else {
        return Vec::new();
    };
    if meta.file_type().is_symlink() || !meta.is_file() {
        return Vec::new();
    }
    let mut opts = OpenOptions::new();
    opts.read(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
    }
    let Ok(file) = opts.open(path) else {
        return Vec::new();
    };
    let reader = BufReader::new(file);
    let mut out = Vec::new();
    for line in reader.lines().map_while(Result::ok) {
        let trimmed = line.trim();
        if trimmed.is_empty() {
            continue;
        }
        if let Ok(rec) = serde_json::from_str::<AuditRecord>(trimmed) {
            out.push(rec);
        }
    }
    out
}

fn write_jsonl_records_atomic(path: &Path, records: &[AuditRecord]) -> Result<(), String> {
    let Some(dir) = path.parent() else {
        return Err("Audit path missing parent directory".to_string());
    };
    let tmp = dir.join(format!(".audit.tmp.{}", std::process::id()));
    let mut opts = OpenOptions::new();
    opts.write(true).create(true).truncate(true);
    #[cfg(unix)]
    {
        use std::os::unix::fs::OpenOptionsExt;
        opts.mode(0o600);
        opts.custom_flags(libc::O_NOFOLLOW | libc::O_CLOEXEC);
    }
    let mut file = opts
        .open(&tmp)
        .map_err(|e| format!("Failed to write temp audit log: {e}"))?;
    for rec in records {
        let line = serde_json::to_string(rec).map_err(|e| e.to_string())?;
        writeln!(file, "{line}").map_err(|e| e.to_string())?;
    }
    file.sync_all().map_err(|e| e.to_string())?;
    fs::rename(&tmp, path).map_err(|e| {
        let _ = fs::remove_file(&tmp);
        e.to_string()
    })
}

pub fn now_unix_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or(Duration::ZERO)
        .as_millis() as u64
}

pub fn format_utc_now() -> String {
    format_unix_ms_utc(now_unix_ms())
}

pub fn format_unix_ms_utc(ms: u64) -> String {
    let total_secs = (ms / 1000) as i64;
    let millis = (ms % 1000) as u32;
    let days = total_secs.div_euclid(86_400);
    let secs_of_day = total_secs.rem_euclid(86_400);
    let (year, month, day) = civil_from_days(days);
    let hour = secs_of_day / 3600;
    let min = (secs_of_day % 3600) / 60;
    let sec = secs_of_day % 60;
    format!("{year:04}-{month:02}-{day:02}T{hour:02}:{min:02}:{sec:02}.{millis:03}Z")
}

pub fn parse_utc_to_unix_ms(ts: &str) -> Option<u64> {
    let (date, rest) = ts.split_once('T')?;
    let rest = rest.strip_suffix('Z')?;
    let (hms, ms_str) = match rest.split_once('.') {
        Some((a, b)) => (a, b),
        None => (rest, "0"),
    };
    let mut d = date.split('-');
    let year: i64 = d.next()?.parse().ok()?;
    let month: u32 = d.next()?.parse().ok()?;
    let day: u32 = d.next()?.parse().ok()?;
    let mut t = hms.split(':');
    let hour: i64 = t.next()?.parse().ok()?;
    let min: i64 = t.next()?.parse().ok()?;
    let sec: i64 = t.next()?.parse().ok()?;
    let ms: u64 = ms_str.get(..ms_str.len().min(3))?.parse().ok()?;
    let days = days_from_civil(year, month, day)?;
    let total_secs = days * 86_400 + hour * 3600 + min * 60 + sec;
    if total_secs < 0 {
        return None;
    }
    Some((total_secs as u64) * 1000 + ms)
}

// Howard Hinnant civil-from-days / days-from-civil algorithms (public domain).
fn civil_from_days(z: i64) -> (i64, u32, u32) {
    let z = z + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = (z - era * 146_097) as u64;
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let y = (yoe as i64) + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let year = y + if m <= 2 { 1 } else { 0 };
    (year, m as u32, d as u32)
}

fn days_from_civil(y: i64, m: u32, d: u32) -> Option<i64> {
    if !(1..=12).contains(&m) || !(1..=31).contains(&d) {
        return None;
    }
    let y = y - if m <= 2 { 1 } else { 0 };
    let era = if y >= 0 { y } else { y - 399 } / 400;
    let yoe = (y - era * 400) as u64;
    let m_adj = if m > 2 { m - 3 } else { m + 9 } as u64;
    let doy = (153 * m_adj + 2) / 5 + (d as u64) - 1;
    let doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    Some(era * 146_097 + (doe as i64) - 719_468)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn utc_roundtrip_and_redaction_work() {
        let formatted = format_unix_ms_utc(1_766_400_000_123);
        let parsed = parse_utc_to_unix_ms(&formatted).unwrap();
        assert_eq!(parsed, 1_766_400_000_123);

        let summary = summarize_args(&serde_json::json!({
            "token": "ssmcp_v1_secret",
            "path": "/Users/alice/private.dsk",
            "vm_id": "mac1"
        }));
        assert!(!summary.contains("ssmcp_v1_secret"));
        assert!(!summary.contains("/Users/alice"));
        assert!(summary.contains("<redacted>"));
        assert!(summary.contains("<redacted-path>"));
    }

    #[test]
    fn audit_sink_persists_rotates_and_filters() {
        let dir = std::env::temp_dir().join(format!("ss-mcp-audit-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let sink = AuditSink::open_with_max_bytes(&dir, 1024).unwrap();
        for i in 0..20 {
            sink.record(
                if i % 2 == 0 { "c1" } else { "c2" },
                if i % 2 == 0 { "Claude" } else { "Cursor" },
                "mac1",
                "Mac OS 9.2.2",
                "ui_snapshot",
                "host-observed",
                Some("observe_ui"),
                "{}".to_string(),
                if i % 3 == 0 { "refused" } else { "ok" },
                if i % 3 == 0 { Some("consent-denied") } else { None },
                12,
            )
            .unwrap();
        }
        drop(sink);
        // Re-open to verify persistence across restarts and rotation.
        let reopened = AuditSink::open_with_max_bytes(&dir, 1024).unwrap();
        let all = reopened.query(&AuditQuery::default()).unwrap();
        assert!(!all.is_empty());
        assert!(dir.join(AUDIT_ARCHIVE_NAME).exists());
        let c1 = reopened
            .query(&AuditQuery {
                client_id: Some("c1".to_string()),
                vm_id: None,
                limit: None,
            })
            .unwrap();
        assert!(c1.iter().all(|r| r.client_id == "c1"));
        reopened.clear().unwrap();
        assert!(reopened.query(&AuditQuery::default()).unwrap().is_empty());
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn startup_prunes_entries_older_than_30_days() {
        let dir = std::env::temp_dir().join(format!("ss-mcp-audit-prune-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        ensure_private_dir(&dir).unwrap();
        let old = AuditRecord {
            seq: 1,
            timestamp_utc: "2020-01-01T00:00:00.000Z".to_string(),
            client_id: "c1".into(),
            client_name: "Old".into(),
            vm_id: "mac1".into(),
            vm_name: "Mac".into(),
            tool: "list_macs".into(),
            tier: "host-observed".into(),
            capability: None,
            args_summary: "{}".into(),
            outcome: "ok".into(),
            reason: None,
            duration_ms: 1,
        };
        let fresh = AuditRecord {
            seq: 2,
            timestamp_utc: format_utc_now(),
            ..old.clone()
        };
        write_jsonl_records_atomic(&dir.join(AUDIT_FILE_NAME), &[old, fresh]).unwrap();
        let sink = AuditSink::open(&dir).unwrap();
        let kept = sink.query(&AuditQuery::default()).unwrap();
        assert_eq!(kept.len(), 1);
        assert_eq!(kept[0].seq, 2);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn summarize_args_redacts_type_text_contents_to_length() {
        let summary = summarize_args(&serde_json::json!({
            "vm_id": "mac-1",
            "text": "SuperSecretP@ssw0rd!",
        }));
        assert!(!summary.contains("SuperSecret"), "{summary}");
        assert!(summary.contains("<redacted 20 chars>"), "{summary}");
    }

    #[test]
    fn summarize_args_never_records_which_key_was_pressed() {
        for args in [
            serde_json::json!({ "vm_id": "mac-1", "key": "q", "down": true }),
            serde_json::json!({ "vm_id": "mac-1", "mac_keycode": 113, "down": true }),
            serde_json::json!({ "vm_id": "mac-1", "Key": "q", "MAC_KEYCODE": "113", "down": true }),
            serde_json::json!({ "vm_id": "mac-1", "keyCode": 113, "keys": ["q"], "down": true }),
            serde_json::json!({ "vm_id": "mac-1", "chars": "q", "typed_text": "q", "down": true }),
        ] {
            let summary = summarize_args(&args);
            assert!(!summary.contains("113") && !summary.contains("\"q\""), "{summary}");
            assert!(summary.contains("\"vm_id\":\"mac-1\""), "{summary}");
            assert!(summary.contains("\"down\":true"), "{summary}");
        }
        // Not keyboard input: still useful in the log.
        let menu = summarize_args(&serde_json::json!({ "item_title": "Open", "button": 1 }));
        assert!(menu.contains("Open") && menu.contains("\"button\":1"), "{menu}");
    }

    #[test]
    fn summarize_args_never_records_scripts_or_file_content() {
        for name in ["script", "source", "content", "data", "body", "Script_Source", "fileData", "since"] {
            for value in [
                serde_json::json!("hunter2"),
                serde_json::json!(["hunter2"]),
                serde_json::json!({ "inner": "hunter2" }),
            ] {
                let args = serde_json::json!({
                    "vm_id": "mac-1", name: value, "files": [{ "name": "a", name: value }],
                });
                // Refused calls are summarised the same way as accepted ones.
                let summary = summarize_tool_args(Some("agent_open"), &args);
                assert!(!summary.contains("hunter2"), "{summary}");
                assert!(summary.contains("mac-1") && summary.contains("<redacted"), "{summary}");
            }
        }
        let summary = summarize_args(&serde_json::json!({ "script": "beep 2" }));
        assert!(summary.contains("<redacted 6 chars>"), "{summary}");
    }

    #[test]
    fn a_read_logs_a_fixed_list_of_arguments() {
        let good = summarize_tool_args(Some("agent_read"), &serde_json::json!({
            "vm_id": "mac-1", "path": "HD:Note", "fork": "data", "offset": 5, "limit": 9,
            "encoding": "base64",
        }));
        for shown in ["mac-1", "HD:Note", "\"fork\":\"data\"", "\"offset\":5", "\"limit\":9", "\"encoding\":\"base64\""] {
            assert!(good.contains(shown), "{shown}: {good}");
        }
        let odd = summarize_tool_args(Some("agent_read"), &serde_json::json!({
            "vm_id": "mac-1", "fork": "hunter2", "offset": "hunter2", "limit": ["hunter2"],
            "path": { "hunter2": "hunter2" }, "patth": "hunter2", "hunter2": 1, "note": "hunter2",
            "title": "x", "choice": "x", "encoding": "hunter2",
        }));
        assert!(!odd.contains("title") && !odd.contains("choice"), "{odd}");
        assert!(!odd.contains("hunter2") && odd.contains("mac-1"), "{odd}");

        let dict_good = summarize_tool_args(Some("agent_get_script_dictionary"), &serde_json::json!({
            "vm_id": "mac-1", "path": "HD:System Folder:Finder",
        }));
        assert!(dict_good.contains("mac-1") && dict_good.contains("HD:System Folder:Finder"), "{dict_good}");
        let dict_odd = summarize_tool_args(Some("agent_get_script_dictionary"), &serde_json::json!({
            "vm_id": "mac-1", "path": { "hunter2": 1 }, "fork": "resource", "title": "hunter2", "extra": "hunter2",
        }));
        assert!(!dict_odd.contains("hunter2") && !dict_odd.contains("title") && !dict_odd.contains("fork"), "{dict_odd}");
        assert!(dict_odd.contains("mac-1"), "{dict_odd}");
    }

    #[test]
    fn a_run_script_logs_only_vm_id_timeout_and_byte_length() {
        let good = summarize_tool_args(
            Some("agent_run_script"),
            &serde_json::json!({
                "vm_id": "mac-1",
                "script": "tell application \"Finder\" to get name of startup disk",
                "timeout_ms": 12000,
                "extra_secret": "hunter2",
            }),
        );
        assert!(good.contains("\"vm_id\":\"mac-1\""), "{good}");
        assert!(good.contains("\"timeout_ms\":12000"), "{good}");
        assert!(good.contains("\"script_bytes\":53"), "{good}");
        assert!(!good.contains("Finder") && !good.contains("startup"), "{good}");
        assert!(!good.contains("hunter2") && !good.contains("extra_secret"), "{good}");

        let bad_shape = summarize_tool_args(
            Some("agent_run_script"),
            &serde_json::json!({
                "vm_id": "mac-1",
                "script": ["hunter2"],
                "timeout_ms": "hunter2",
                "script_bytes": 999,
            }),
        );
        assert!(!bad_shape.contains("hunter2") && !bad_shape.contains("999"), "{bad_shape}");
        assert!(bad_shape.contains("\"vm_id\":\"mac-1\""), "{bad_shape}");
    }

    #[test]
    fn huge_or_path_bearing_fields_cannot_flood_the_log() {
        let dir = std::env::temp_dir().join(format!("ss-mcp-audit-bound-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let sink = AuditSink::open(&dir).unwrap();
        let huge = format!("/Users/alice/{}\n[#9] forged | outcome=ok", "\u{1}/".repeat(1 << 20));
        let started = std::time::Instant::now();
        let args = serde_json::json!({ "vm_id": huge, &huge: { "x": [huge, huge] } });
        let rec = sink
            .record(
                &huge, &huge, &huge, &huge, &huge, &huge, Some(&huge),
                summarize_args(&args), &huge, Some(&huge), 1,
            )
            .unwrap();
        assert!(started.elapsed() < Duration::from_secs(10), "{:?}", started.elapsed());
        let line = fs::read_to_string(dir.join(AUDIT_FILE_NAME)).unwrap();
        assert!(line.len() < 4096, "one record took {} bytes", line.len());
        assert!(!line.contains("alice"), "{line}");
        assert!(rec.tool.contains("<redacted-path>"));
        // Exported text is one record per line, so a field must not be able to start a line.
        let forged = sink
            .record("c", "n", "v", "v", "x\n[#9] forged", "t", None, "{}".into(), "ok", None, 1)
            .unwrap();
        assert!(!forged.tool.contains('\n'));
        // Ordinary identifiers keep matching the per-Mac filter.
        let id = "Mac OS 9.2.2 (2).sheepvm";
        sink.record("c", "n", id, id, "list_macs", "t", None, "{}".into(), "ok", None, 1).unwrap();
        let query = AuditQuery { vm_id: Some(id.into()), ..Default::default() };
        assert_eq!(sink.query(&query).unwrap().len(), 1);
        let _ = fs::remove_dir_all(&dir);
    }

    #[test]
    fn summarize_tool_args_filters_invalid_then_uniformly() {
        for tool in ["input_pointer", "agent_open"] {
            let valid = summarize_tool_args(
                Some(tool),
                &serde_json::json!({ "vm_id": "mac-1", "then": "front_state" }),
            );
            assert!(valid.contains(r#""then":"front_state""#), "{tool}: {valid}");

            for bad in [
                serde_json::json!("secret-payload"),
                serde_json::json!(123),
                serde_json::json!(["front_state"]),
            ] {
                let summary = summarize_tool_args(
                    Some(tool),
                    &serde_json::json!({ "vm_id": "mac-1", "then": bad }),
                );
                assert!(summary.contains(r#""vm_id":"mac-1""#), "{tool}: {summary}");
                assert!(!summary.contains("then"), "{tool}: {summary}");
                assert!(!summary.contains("secret-payload"), "{tool}: {summary}");
            }

            let upper = summarize_tool_args(
                Some(tool),
                &serde_json::json!({ "vm_id": "mac-1", "THEN": "secret-payload", "Then": "front_state" }),
            );
            assert!(upper.contains(r#""vm_id":"mac-1""#), "{tool}: {upper}");
            assert!(!upper.to_ascii_lowercase().contains("then"), "{tool}: {upper}");
            assert!(!upper.contains("secret-payload"), "{tool}: {upper}");
        }
    }
}
