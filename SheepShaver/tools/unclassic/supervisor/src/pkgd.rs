//! Synchronous Unix domain socket client for uc-pkgd + Creator code registry + install gate.

use crate::icons::{fallback_classic_suite, quantize_png_to_classic_suite, ClassicIconSuite};
use base64::engine::general_purpose::STANDARD as B64;
use base64::Engine as _;
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, HashSet};
use std::fs;
use std::io::{BufRead, BufReader, Read, Write};
use std::os::unix::net::UnixStream;
use std::path::{Path, PathBuf};
use std::time::Duration;

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct ManifestEntry {
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub executable: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub args: Option<Vec<String>>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub package: Option<String>,
    #[serde(default, skip_serializing_if = "Option::is_none")]
    pub flatpak_id: Option<String>,
}

#[derive(Clone, Debug, Deserialize, Serialize)]
pub struct GuestManifest {
    pub apps: BTreeMap<String, ManifestEntry>,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct PkgdHello {
    pub ok: bool,
    #[serde(default)]
    pub version: u32,
    #[serde(default)]
    pub distro: String,
    #[serde(default)]
    pub zram_active: bool,
    #[serde(default)]
    pub audio_ready: bool,
    #[serde(default)]
    pub flatpak_remotes: Vec<String>,
    #[serde(default)]
    pub installed_count: usize,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct InstalledFlatpak {
    pub flatpak_id: String,
    #[serde(default)]
    pub name: String,
    #[serde(default)]
    pub version: String,
    #[serde(default)]
    pub origin: String,
    #[serde(default)]
    pub app_id: String,
    #[serde(default)]
    pub in_manifest: bool,
    #[serde(default)]
    pub icon_png_base64: String,
    #[serde(default)]
    pub icon_svg_base64: String,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
struct PkgdResponse {
    #[serde(default)]
    id: String,
    #[serde(default)]
    op: String,
    #[serde(default)]
    ok: bool,
    #[serde(default)]
    error: String,
    #[serde(default)]
    version: u32,
    #[serde(default)]
    distro: String,
    #[serde(default)]
    zram_active: bool,
    #[serde(default)]
    audio_ready: bool,
    #[serde(default)]
    flatpak_remotes: Vec<String>,
    #[serde(default)]
    installed_count: usize,
    #[serde(default)]
    apps: Vec<InstalledFlatpak>,
    #[serde(default)]
    flatpak_id: String,
    #[serde(default)]
    app_id: String,
    #[serde(default)]
    icon_png_base64: String,
    #[serde(default)]
    icon_svg_base64: String,
}

pub struct PkgdClient {
    sock_path: PathBuf,
    timeout: Duration,
    seq: u64,
}

impl PkgdClient {
    pub fn new(sock_path: impl Into<PathBuf>, timeout: Duration) -> Self {
        Self {
            sock_path: sock_path.into(),
            timeout,
            seq: 0,
        }
    }

    fn call(&mut self, req_obj: serde_json::Value, timeout: Duration) -> Result<PkgdResponse, String> {
        let mut stream = UnixStream::connect(&self.sock_path)
            .map_err(|e| format!("connect {}: {e}", self.sock_path.display()))?;
        let _ = stream.set_read_timeout(Some(timeout));
        let _ = stream.set_write_timeout(Some(timeout));
        let mut line = serde_json::to_vec(&req_obj).map_err(|e| e.to_string())?;
        line.push(b'\n');
        stream.write_all(&line).map_err(|e| format!("write uc.pkg: {e}"))?;
        const MAX_PKGD_REPLY_BYTES: u64 = 16 * 1024 * 1024;
        let mut reader = BufReader::new(stream.take(MAX_PKGD_REPLY_BYTES + 1));
        let mut reply = String::new();
        let n = reader
            .read_line(&mut reply)
            .map_err(|e| format!("read uc.pkg: {e}"))?;
        if reply.len() as u64 > MAX_PKGD_REPLY_BYTES {
            return Err("uc-pkgd reply exceeds 16 MiB limit".into());
        }
        if n == 0 {
            return Err("EOF waiting for uc-pkgd reply".into());
        }
        let parsed: PkgdResponse =
            serde_json::from_str(&reply).map_err(|e| format!("invalid uc-pkgd json: {e}"))?;
        if !parsed.ok {
            return Err(if parsed.error.is_empty() {
                format!("uc-pkgd {} failed", parsed.op)
            } else {
                parsed.error
            });
        }
        Ok(parsed)
    }

    fn next_id(&mut self) -> String {
        self.seq += 1;
        format!("rs-{}", self.seq)
    }

    pub fn hello(&mut self) -> Result<PkgdHello, String> {
        let id = self.next_id();
        let resp = self.call(serde_json::json!({"id": id, "op": "hello"}), self.timeout)?;
        Ok(PkgdHello {
            ok: resp.ok,
            version: resp.version,
            distro: resp.distro,
            zram_active: resp.zram_active,
            audio_ready: resp.audio_ready,
            flatpak_remotes: resp.flatpak_remotes,
            installed_count: resp.installed_count,
        })
    }

    pub fn list_installed(&mut self) -> Result<Vec<InstalledFlatpak>, String> {
        let id = self.next_id();
        let resp = self.call(
            serde_json::json!({"id": id, "op": "list-installed"}),
            self.timeout,
        )?;
        Ok(resp.apps)
    }

    pub fn install(&mut self, flatpak_id: &str) -> Result<(String, ClassicIconSuite), String> {
        let id = self.next_id();
        let resp = self.call(
            serde_json::json!({"id": id, "op": "install", "flatpak_id": flatpak_id, "remote": "flathub"}),
            Duration::from_secs(600),
        )?;
        let app_id = if resp.app_id.is_empty() {
            flatpak_id.to_ascii_lowercase()
        } else {
            resp.app_id.clone()
        };
        let suite = icon_suite_from_b64(&app_id, &resp.icon_png_base64);
        Ok((app_id, suite))
    }

    pub fn uninstall(&mut self, flatpak_id: &str) -> Result<(), String> {
        let id = self.next_id();
        let _ = self.call(
            serde_json::json!({"id": id, "op": "uninstall", "flatpak_id": flatpak_id}),
            Duration::from_secs(180),
        )?;
        Ok(())
    }
}

pub fn icon_suite_from_b64(app_id: &str, png_b64: &str) -> ClassicIconSuite {
    if !png_b64.is_empty() {
        if let Ok(raw) = B64.decode(png_b64) {
            if let Some(suite) = quantize_png_to_classic_suite(&raw) {
                return suite;
            }
        }
    }
    fallback_classic_suite(app_id)
}

/// Allocates deterministic Classic Mac Creator codes (`U000`..`UZZZ`) per app_id.
#[derive(Clone, Debug, Default, Serialize, Deserialize)]
pub struct CreatorRegistry {
    #[serde(default)]
    pub by_app: BTreeMap<String, String>,
}

const CREATOR_ALPHABET: &[u8] = b"0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";

impl CreatorRegistry {
    pub fn load_or_default(path: &Path) -> Self {
        let Ok(data) = fs::read(path) else {
            return Self::default();
        };
        serde_json::from_slice(&data).unwrap_or_default()
    }

    pub fn save_atomic(&self, path: &Path) -> Result<(), String> {
        if let Some(parent) = path.parent() {
            fs::create_dir_all(parent).map_err(|e| format!("mkdir {}: {e}", parent.display()))?;
        }
        let data = serde_json::to_vec_pretty(self).map_err(|e| e.to_string())?;
        let tmp = path.with_extension("json.tmp");
        fs::write(&tmp, &data).map_err(|e| format!("write {}: {e}", tmp.display()))?;
        fs::rename(&tmp, path).map_err(|e| format!("rename {}: {e}", path.display()))?;
        Ok(())
    }

    pub fn allocate(&mut self, app_id: &str) -> [u8; 4] {
        if let Some(existing) = self.by_app.get(app_id) {
            if existing.len() == 4 {
                let mut arr = [0u8; 4];
                arr.copy_from_slice(existing.as_bytes());
                return arr;
            }
        }
        // Built-in friendly Creators for core appliance apps when present.
        let reserved: &[(&str, &str)] = &[
            ("firefox", "UcWb"),
            ("geany", "UcGe"),
            ("terminal", "UcSh"),
            ("volume", "UcVs"),
            ("notes-1", "UcNo"),
            ("notes-2", "UcN2"),
        ];
        let used: HashSet<&str> = self.by_app.values().map(String::as_str).collect();
        for &(known_id, code) in reserved {
            if app_id == known_id && !used.contains(code) {
                self.by_app.insert(app_id.to_string(), code.to_string());
                return *code.as_bytes().first_chunk::<4>().unwrap();
            }
        }
        // Deterministic U000..UZZZ space (46,656 distinct creators).
        for a in CREATOR_ALPHABET {
            for b in CREATOR_ALPHABET {
                for c in CREATOR_ALPHABET {
                    let cand = [b'U', *a, *b, *c];
                    let cand_str = std::str::from_utf8(&cand).unwrap();
                    if !used.contains(cand_str) {
                        self.by_app.insert(app_id.to_string(), cand_str.to_string());
                        return cand;
                    }
                }
            }
        }
        *b"UZZZ"
    }
}

/// Binary listing item returned inside UC3H_LIST_REPLY.
#[derive(Clone, Debug)]
pub struct CatalogItem {
    pub app_id: String,
    pub flatpak_id: String,
    pub title: String,
    pub caps: u8,
    pub creator: [u8; 4],
    pub installed: bool,
    pub icon: ClassicIconSuite,
}

impl CatalogItem {
    pub fn pack_wire(&self) -> Vec<u8> {
        let mut out = Vec::new();
        let app_b = self.app_id.as_bytes();
        let fp_b = self.flatpak_id.as_bytes();
        let title_b = self.title.as_bytes();
        out.push(app_b.len().min(64) as u8);
        out.push(fp_b.len().min(255) as u8);
        out.push(title_b.len().min(31) as u8);
        out.push(self.caps);
        out.extend_from_slice(&self.creator);
        out.push(if self.installed { 1 } else { 0 });
        out.extend_from_slice(&app_b[..app_b.len().min(64)]);
        out.extend_from_slice(&fp_b[..fp_b.len().min(255)]);
        out.extend_from_slice(&title_b[..title_b.len().min(31)]);
        out.extend_from_slice(&self.icon.to_wire());
        out
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn creator_allocation_unique_and_persistent() {
        let tmp = std::env::temp_dir().join(format!("uc-creators-{}.json", std::process::id()));
        let _ = fs::remove_file(&tmp);
        let mut reg = CreatorRegistry::default();
        assert_eq!(&reg.allocate("firefox"), b"UcWb");
        let c1 = reg.allocate("org.gnome.calculator");
        let c2 = reg.allocate("org.gimp.gimp");
        assert_eq!(c1[0], b'U');
        assert_ne!(c1, c2);
        reg.save_atomic(&tmp).unwrap();
        let mut reg2 = CreatorRegistry::load_or_default(&tmp);
        assert_eq!(reg2.allocate("org.gnome.calculator"), c1);
        let _ = fs::remove_file(&tmp);
    }
}
