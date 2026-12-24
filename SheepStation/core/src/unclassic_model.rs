//! Persisted UnClassic settings and the companion approval protocol.
//! Runtime verification, process ownership and approval dialogs live in the app.
use serde::{Deserialize, Serialize};

pub const MIN_UNCLASSIC_RAM_MB: u32 = 128;

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct Installation {
    pub enabled: bool,
    pub token: String,
}

pub fn valid_token(token: &str) -> bool {
    token.len() == 32
        && token
            .bytes()
            .all(|b| b.is_ascii_digit() || (b'a'..=b'f').contains(&b))
}

#[derive(Debug, Clone, PartialEq, Eq, Deserialize)]
pub struct ApprovalRequest {
    pub id: u64,
    pub op: String,
    pub flatpak_id: String,
    #[serde(default)]
    pub title: String,
}

fn valid_flatpak_id(id: &str) -> bool {
    if id.is_empty() || id.len() > 255 || id.contains("..") {
        return false;
    }
    let parts: Vec<&str> = id.split('.').collect();
    if parts.len() < 3 {
        return false;
    }
    for (idx, part) in parts.iter().enumerate() {
        let b = part.as_bytes();
        if b.is_empty() {
            return false;
        }
        let first_ok = if idx == 0 {
            b[0].is_ascii_alphabetic() || b[0] == b'_'
        } else {
            b[0].is_ascii_alphanumeric() || b[0] == b'_'
        };
        if !first_ok
            || !b[1..]
                .iter()
                .all(|&c| c.is_ascii_alphanumeric() || c == b'_' || c == b'-')
        {
            return false;
        }
    }
    true
}

pub fn parse_approval_request(line: &str) -> Option<ApprovalRequest> {
    let raw = line.trim().strip_prefix("APPROVAL_REQ ")?;
    let req: ApprovalRequest = serde_json::from_str(raw).ok()?;
    if req.id == 0 || (req.op != "install" && req.op != "remove") {
        return None;
    }
    if !valid_flatpak_id(&req.flatpak_id) {
        return None;
    }
    Some(req)
}

pub fn format_approval_reply(id: u64, approved: bool) -> String {
    let reply = serde_json::json!({ "id": id, "approved": approved }).to_string();
    format!("APPROVAL_RES {reply}\n")
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn disabled_installation_preserves_the_pairing_token() {
        let saved = serde_json::json!({"enabled": false, "token": "b".repeat(32)});
        let installation: Installation = serde_json::from_value(saved.clone()).unwrap();
        assert!(!installation.enabled);
        assert!(valid_token(&installation.token));
        assert_eq!(serde_json::to_value(installation).unwrap(), saved);
    }

    #[test]
    fn approval_requires_a_known_operation_and_a_package_id() {
        for (op, id, valid) in [
            ("install", "org.gnome.Calculator", true),
            ("remove", "org.gnome.Calculator", true),
            ("install", "org.gnome../application", false),
            ("run", "org.gnome.Calculator", false),
        ] {
            let line = format!(
                "APPROVAL_REQ {}",
                serde_json::json!({
                    "id": 13, "op": op, "flatpak_id": id
                })
            );
            assert_eq!(parse_approval_request(&line).is_some(), valid);
        }
    }
}
