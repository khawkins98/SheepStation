//! Application catalog, capability classification, uc-pkgd manifest sync, and install approval gate.

use super::server::MuxSupervisor;
use super::MAX_CONTROL_REPLY_BYTES;
use crate::icons::{fallback_classic_suite, ClassicIconSuite};
use crate::pkgd::{CatalogItem, InstalledFlatpak, ManifestEntry};
use crate::protocol::{
    pack_host_msg, valid_app_id, UC3H_INSTALL_REPLY, UC3H_LIST_REPLY, UC3_MAX_INBOX_CHUNK,
    UC3_MAX_INBOX_FILE, UC3_MAX_INBOX_NAME, UC3_MAX_URL_LEN,
};
use std::collections::HashMap;
use std::time::{Duration, Instant};

pub const UC_PROF_CAP_NONE: u8 = 0;
pub const UC_PROF_CAP_BROWSER: u8 = 1;
pub const UC_PROF_CAP_DOCUMENT: u8 = 2;

pub struct ApprovalDecision {
    pub id: u64,
    pub approved: bool,
}

#[derive(Debug, Clone)]
pub(crate) struct PendingApproval {
    pub(crate) id: u64,
    pub(crate) cid: usize,
    pub(crate) op_kind: u8,
    pub(crate) flatpak_id: String,
    pub(crate) deadline: Instant,
}

pub(crate) const CURATED_FLATHUB: &[(&str, &str)] = &[
    ("org.gnome.Calculator", "Calculator"),
    ("org.gnome.TextEditor", "Text Editor"),
    ("org.gimp.GIMP", "GIMP"),
    ("io.github.celluloid_player.Celluloid", "Celluloid"),
    ("org.libreoffice.LibreOffice", "LibreOffice"),
];

pub(crate) enum PkgJob {
    List {
        cid: Option<usize>,
    },
    Install {
        cid: usize,
        op_kind: u8,
        flatpak_id: String,
    },
}

pub(crate) enum PkgResult {
    List {
        cid: Option<usize>,
        installed: Result<Vec<InstalledFlatpak>, String>,
    },
    Install {
        cid: usize,
        op_kind: u8,
        flatpak_id: String,
        res: Result<Option<(String, Box<ClassicIconSuite>)>, String>,
    },
}

/// Classify Classic Mac profile capabilities (`UC_PROF_CAP_*`) for an app entry:
/// - `1` (`UC_PROF_CAP_BROWSER`) for web browsers
/// - `0` (`UC_PROF_CAP_NONE`) for non-document utilities (calculators, clocks, etc.)
/// - `2` (`UC_PROF_CAP_DOCUMENT`) for editors, viewers, and document-oriented apps
pub fn classify_app_caps(app_id: &str, flatpak_id: &str) -> u8 {
    let app = app_id.to_ascii_lowercase();
    let fp = flatpak_id.to_ascii_lowercase();

    const BROWSER_APPS: &[&str] = &[
        "firefox",
        "chromium",
        "epiphany",
        "midori",
        "librewolf",
        "org.mozilla.firefox",
        "org.chromium.chromium",
        "com.google.chrome",
        "org.gnome.epiphany",
        "com.brave.browser",
        "org.midori_browser.midori",
        "io.gitlab.librewolf-community",
        "one.ablaze.floorp",
        "app.zen_browser.zen",
    ];
    if BROWSER_APPS.contains(&app.as_str()) || (!fp.is_empty() && BROWSER_APPS.contains(&fp.as_str()))
    {
        return UC_PROF_CAP_BROWSER;
    }

    const UTILITY_APPS: &[&str] = &[
        "galculator",
        "calculator",
        "gnome-calculator",
        "xcalc",
        "kcalc",
        "qalculate",
        "org.gnome.calculator",
        "org.kde.kcalc",
        "io.github.qalculate.qalculate-qt",
        "io.github.qalculate.qalculate-gtk",
        "org.gnome.clocks",
        "org.gnome.weather",
        "org.gnome.maps",
        "org.gnome.characters",
        "org.gnome.logs",
        "org.gnome.systemmonitor",
        "org.gnome.baobab",
        "org.gnome.calendar",
        "org.gnome.contacts",
        "org.gnome.dictionary",
    ];
    if UTILITY_APPS.contains(&app.as_str())
        || (!fp.is_empty() && UTILITY_APPS.contains(&fp.as_str()))
    {
        return UC_PROF_CAP_NONE;
    }

    UC_PROF_CAP_DOCUMENT
}

pub fn valid_flatpak_id(id: &str) -> bool {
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
        if !first_ok {
            return false;
        }
        if !b[1..]
            .iter()
            .all(|&c| c.is_ascii_alphanumeric() || c == b'_' || c == b'-')
        {
            return false;
        }
    }
    true
}

pub(crate) fn valid_http_url(url: &[u8]) -> bool {
    if url.len() < 8 || url.len() > UC3_MAX_URL_LEN {
        return false;
    }
    let scheme_ok = (url.len() > 7 && url[..7].eq_ignore_ascii_case(b"http://"))
        || (url.len() > 8 && url[..8].eq_ignore_ascii_case(b"https://"));
    scheme_ok && url.iter().all(|&b| (0x21..=0x7E).contains(&b))
}

fn valid_inbox_name(name: &[u8]) -> bool {
    if name.is_empty() || name.len() > UC3_MAX_INBOX_NAME || name[0] == b'.' {
        return false;
    }
    name.iter()
        .all(|&c| (0x20..=0x7E).contains(&c) && c != b'/' && c != b'\\' && c != b':')
}

pub(crate) fn valid_inbox_put(p: &[u8]) -> bool {
    if p.len() < 11 {
        return false;
    }
    let commit = p[0];
    if commit != 0 && commit != 1 {
        return false;
    }
    let offset = u32::from_be_bytes([p[1], p[2], p[3], p[4]]);
    let total = u32::from_be_bytes([p[5], p[6], p[7], p[8]]);
    let nlen = p[9] as usize;
    if p.len() < 10 + nlen {
        return false;
    }
    if !valid_inbox_name(&p[10..10 + nlen]) {
        return false;
    }
    let chunk_len = p.len() - (10 + nlen);
    total <= UC3_MAX_INBOX_FILE as u32
        && chunk_len <= UC3_MAX_INBOX_CHUNK
        && (offset as u64) + (chunk_len as u64) <= (total as u64)
}

fn sanitize_hfs_title(raw: &str, fallback: &str) -> String {
    let mut s: String = raw
        .chars()
        .map(|c| {
            let b = c as u32;
            if (0x20..=0x7E).contains(&b) && c != ':' {
                c
            } else {
                ' '
            }
        })
        .collect();
    let trimmed = s.trim_start_matches(['.', ' ']).trim_end();
    s = trimmed.to_string();
    if s.is_empty() {
        s = fallback.to_string();
    }
    s.chars().take(31).collect()
}

pub(crate) fn friendly_title_for(app_id: &str, flatpak_id: &str, explicit_name: &str) -> String {
    for &(fp, label) in CURATED_FLATHUB {
        if flatpak_id == fp || app_id == fp.to_ascii_lowercase() {
            return label.to_string();
        }
    }
    match app_id {
        "firefox" => "Firefox".into(),
        "geany" => "Geany".into(),
        _ => {
            if !explicit_name.is_empty() {
                sanitize_hfs_title(explicit_name, app_id)
            } else if let Some(last) = flatpak_id.rsplit('.').next() {
                if !last.is_empty() {
                    return sanitize_hfs_title(last, app_id);
                }
                sanitize_hfs_title(app_id, "App")
            } else {
                sanitize_hfs_title(app_id, "App")
            }
        }
    }
}

impl MuxSupervisor {
    /// Kick off an asynchronous background `uc-pkgd list-installed` sync so the
    /// supervisor manifest reflects installed Flatpaks after boot or `--lazy` recycle.
    pub fn trigger_manifest_sync(&mut self) {
        if self.bg_sync_in_flight {
            return;
        }
        self.bg_sync_in_flight = true;
        if self.pkg_tx.send(PkgJob::List { cid: None }).is_err() {
            self.bg_sync_in_flight = false;
        }
    }

    pub(crate) fn sync_manifest_from_installed(&mut self, installed: &[InstalledFlatpak]) {
        self.manifest_synced = true;
        // Preserve native entries (flatpak_id: None) and rebuild Flatpak entries
        // authoritatively from uc-pkgd's live installed/manifest list.
        self.cfg
            .manifest
            .apps
            .retain(|_, entry| entry.flatpak_id.is_none());
        for inst in installed {
            if !inst.in_manifest || inst.flatpak_id.is_empty() {
                continue;
            }
            let aid = if inst.app_id.is_empty() {
                inst.flatpak_id.to_ascii_lowercase()
            } else {
                inst.app_id.clone()
            };
            if !valid_app_id(&aid) {
                continue;
            }
            if self
                .cfg
                .manifest
                .apps
                .get(&aid)
                .is_some_and(|existing| existing.flatpak_id.is_none())
            {
                continue;
            }
            self.cfg.manifest.apps.insert(
                aid,
                ManifestEntry {
                    flatpak_id: Some(inst.flatpak_id.clone()),
                },
            );
        }
    }

    pub(crate) fn handle_list(&mut self, cid: usize) {
        self.pkg_in_flight += 1;
        if self.pkg_tx.send(PkgJob::List { cid: Some(cid) }).is_err() {
            self.pkg_in_flight = self.pkg_in_flight.saturating_sub(1);
            let payload = [0u8, 0u8];
            self.queue_client_msg(cid, pack_host_msg(UC3H_LIST_REPLY, 0, &payload));
        }
    }

    fn emit_install_notice(&mut self, cid: usize, flags: u16, msg: &[u8]) {
        let take = msg.len().min(512);
        let mut out = Vec::with_capacity(3 + take);
        out.push(0u8);
        out.extend_from_slice(&(take as u16).to_be_bytes());
        out.extend_from_slice(&msg[..take]);
        self.queue_client_msg(cid, pack_host_msg(UC3H_INSTALL_REPLY, flags, &out));
    }

    fn enqueue_install_job(&mut self, cid: usize, op_kind: u8, flatpak_id: String) {
        self.pkg_in_flight += 1;
        if self
            .pkg_tx
            .send(PkgJob::Install {
                cid,
                op_kind,
                flatpak_id,
            })
            .is_err()
        {
            self.pkg_in_flight = self.pkg_in_flight.saturating_sub(1);
            self.emit_install_notice(cid, 2, b"pkgd worker unavailable");
        }
    }

    pub(crate) fn handle_install_req(&mut self, cid: usize, payload: &[u8]) {
        if payload.len() < 2 {
            let mut err = vec![0u8, 0, 11];
            err.extend_from_slice(b"bad install");
            self.queue_client_msg(cid, pack_host_msg(UC3H_INSTALL_REPLY, 2, &err));
            return;
        }
        let op_kind = payload[0]; // 1 = install, 0 = uninstall
        let flen = payload[1] as usize;
        if (op_kind != 0 && op_kind != 1) || payload.len() != 2 + flen || flen == 0 {
            let mut err = vec![0u8, 0, 14];
            err.extend_from_slice(b"bad flatpak id");
            self.queue_client_msg(cid, pack_host_msg(UC3H_INSTALL_REPLY, 2, &err));
            return;
        }
        let Ok(flatpak_str) = std::str::from_utf8(&payload[2..]) else {
            self.emit_install_notice(cid, 2, b"bad flatpak id");
            return;
        };
        if !valid_flatpak_id(flatpak_str) {
            self.emit_install_notice(cid, 2, b"bad flatpak id");
            return;
        }
        let flatpak_id = flatpak_str.to_owned();
        if self.cfg.auto_approve_install {
            self.enqueue_install_job(cid, op_kind, flatpak_id);
            return;
        }
        if !self.cfg.approval_channel || self.approval_rx.is_none() {
            self.emit_install_notice(cid, 1, b"install requires host approval");
            return;
        }
        if self.pending_approval.is_some() {
            self.emit_install_notice(cid, 1, b"approval already pending");
            return;
        }
        let id = self.next_approval_id;
        self.next_approval_id = self.next_approval_id.saturating_add(1);
        let op = if op_kind == 1 { "install" } else { "remove" };
        let title = friendly_title_for(&flatpak_id.to_ascii_lowercase(), &flatpak_id, "");
        let req_json = serde_json::json!({
            "id": id,
            "op": op,
            "flatpak_id": flatpak_id,
            "title": title,
        });
        let line = format!("APPROVAL_REQ {req_json}");
        (self.approval_sink)(&line);
        self.pending_approval = Some(PendingApproval {
            id,
            cid,
            op_kind,
            flatpak_id,
            deadline: Instant::now() + Duration::from_secs(90),
        });
    }

    pub(crate) fn apply_pkg_result(&mut self, res: PkgResult) {
        match res {
            PkgResult::List { cid, installed } => {
                if cid.is_none() {
                    self.bg_sync_in_flight = false;
                }
                let installed = match installed {
                    Ok(list) => {
                        self.sync_manifest_from_installed(&list);
                        list
                    }
                    Err(e) => {
                        eprintln!("uc-supervisor pkgd list-installed failed: {e}");
                        Vec::new()
                    }
                };
                self.flush_pending_opens();

                let Some(cid) = cid else {
                    return;
                };
                if !self.clients.contains_key(&cid) {
                    return;
                }
                let mut installed_map: HashMap<String, InstalledFlatpak> = HashMap::new();
                for a in installed {
                    let aid = if a.app_id.is_empty() {
                        a.flatpak_id.to_ascii_lowercase()
                    } else {
                        a.app_id.clone()
                    };
                    installed_map.insert(aid, a);
                }

                let mut items = Vec::new();
                for (app_id, entry) in &self.cfg.manifest.apps {
                    let creator = self.creators.allocate(app_id);
                    let fp = entry.flatpak_id.clone().unwrap_or_default();
                    let (icon, title) = if let Some(inst) = installed_map.remove(app_id) {
                        let ic = if inst.icon_png_base64.is_empty() {
                            fallback_classic_suite(app_id)
                        } else {
                            crate::pkgd::icon_suite_from_b64(app_id, &inst.icon_png_base64)
                        };
                        let t = friendly_title_for(app_id, &fp, &inst.name);
                        (ic, t)
                    } else {
                        (
                            fallback_classic_suite(app_id),
                            friendly_title_for(app_id, &fp, ""),
                        )
                    };
                    let caps = classify_app_caps(app_id, &fp);
                    items.push(CatalogItem {
                        app_id: app_id.clone(),
                        flatpak_id: fp,
                        title,
                        caps,
                        creator,
                        installed: true,
                        icon,
                    });
                }
                for (aid, inst) in installed_map {
                    if items.iter().any(|x| {
                        x.app_id == aid
                            || (!inst.flatpak_id.is_empty() && x.flatpak_id == inst.flatpak_id)
                    }) {
                        continue;
                    }
                    let creator = self.creators.allocate(&aid);
                    let icon = crate::pkgd::icon_suite_from_b64(&aid, &inst.icon_png_base64);
                    let title = friendly_title_for(&aid, &inst.flatpak_id, &inst.name);
                    let caps = classify_app_caps(&aid, &inst.flatpak_id);
                    items.push(CatalogItem {
                        app_id: aid,
                        flatpak_id: inst.flatpak_id,
                        title,
                        caps,
                        creator,
                        installed: inst.in_manifest,
                        icon,
                    });
                }
                for &(fp, label) in CURATED_FLATHUB {
                    let fp_low = fp.to_ascii_lowercase();
                    if items.iter().any(|x| x.flatpak_id == fp || x.app_id == fp_low) {
                        continue;
                    }
                    let creator = self.creators.allocate(&fp_low);
                    let caps = classify_app_caps(&fp_low, fp);
                    items.push(CatalogItem {
                        app_id: fp_low.clone(),
                        flatpak_id: fp.to_string(),
                        title: label.to_string(),
                        caps,
                        creator,
                        installed: false,
                        icon: fallback_classic_suite(&fp_low),
                    });
                }
                let _ = self
                    .creators
                    .save_atomic(&self.cfg.state_dir.join("creators.json"));

                let mut packed_count: u16 = 0;
                let mut payload = vec![0u8, 0u8];
                for item in items.into_iter().take(u16::MAX as usize) {
                    let wire = item.pack_wire();
                    if payload.len().saturating_add(wire.len()) > MAX_CONTROL_REPLY_BYTES {
                        break;
                    }
                    payload.extend_from_slice(&wire);
                    packed_count += 1;
                }
                payload[0..2].copy_from_slice(&packed_count.to_be_bytes());
                self.queue_client_msg(cid, pack_host_msg(UC3H_LIST_REPLY, packed_count, &payload));
            }
            PkgResult::Install {
                cid,
                op_kind,
                flatpak_id,
                res,
            } => {
                let reply = match res {
                    Ok(Some((app_id, icon))) if op_kind == 1 => {
                        let creator = self.creators.allocate(&app_id);
                        let _ = self
                            .creators
                            .save_atomic(&self.cfg.state_dir.join("creators.json"));
                        let title = friendly_title_for(&app_id, &flatpak_id, "");
                        let caps = classify_app_caps(&app_id, &flatpak_id);
                        let item = CatalogItem {
                            app_id: app_id.clone(),
                            flatpak_id: flatpak_id.clone(),
                            title,
                            caps,
                            creator,
                            installed: true,
                            icon: *icon,
                        };
                        self.cfg.manifest.apps.insert(
                            app_id,
                            ManifestEntry {
                                flatpak_id: Some(flatpak_id),
                            },
                        );
                        let mut p = vec![1u8];
                        p.extend_from_slice(&item.pack_wire());
                        pack_host_msg(UC3H_INSTALL_REPLY, 0, &p)
                    }
                    Ok(_) => {
                        let low = flatpak_id.to_ascii_lowercase();
                        let matched_keys: Vec<String> = self
                            .cfg
                            .manifest
                            .apps
                            .iter()
                            .filter(|(k, e)| {
                                e.flatpak_id.as_deref() == Some(flatpak_id.as_str()) || *k == &low
                            })
                            .map(|(k, _)| k.clone())
                            .collect();
                        let removed_aid = matched_keys.first().cloned().unwrap_or(low);
                        for k in matched_keys {
                            self.cfg.manifest.apps.remove(&k);
                        }
                        let title = friendly_title_for(&removed_aid, &flatpak_id, "");
                        let caps = classify_app_caps(&removed_aid, &flatpak_id);
                        let creator = self.creators.allocate(&removed_aid);
                        let item = CatalogItem {
                            app_id: removed_aid,
                            flatpak_id,
                            title,
                            caps,
                            creator,
                            installed: false,
                            icon: fallback_classic_suite("uninstalled"),
                        };
                        let mut p = vec![1u8];
                        p.extend_from_slice(&item.pack_wire());
                        pack_host_msg(UC3H_INSTALL_REPLY, 0, &p)
                    }
                    Err(e) => {
                        let eb = e.as_bytes();
                        let take = eb.len().min(512);
                        let mut p = vec![0u8];
                        p.extend_from_slice(&(take as u16).to_be_bytes());
                        p.extend_from_slice(&eb[..take]);
                        pack_host_msg(UC3H_INSTALL_REPLY, 2, &p)
                    }
                };
                self.queue_client_msg(cid, reply);
            }
        }
    }

    pub(crate) fn poll_approval(&mut self) {
        let mut decisions = Vec::new();
        if let Some(rx) = &self.approval_rx {
            while let Ok(dec) = rx.try_recv() {
                decisions.push(dec);
            }
        }
        for dec in decisions {
            if let Some(pa) = &self.pending_approval {
                if pa.id == dec.id {
                    let pa = self.pending_approval.take().expect("pending checked");
                    if !self.clients.contains_key(&pa.cid) {
                        continue;
                    }
                    if dec.approved {
                        self.enqueue_install_job(pa.cid, pa.op_kind, pa.flatpak_id);
                    } else {
                        self.emit_install_notice(pa.cid, 1, b"denied by host");
                    }
                }
            }
        }
        if let Some(pa) = &self.pending_approval {
            if !self.clients.contains_key(&pa.cid) {
                self.pending_approval = None;
            } else if Instant::now() >= pa.deadline {
                let pa = self.pending_approval.take().expect("pending checked");
                self.emit_install_notice(pa.cid, 1, b"install cancelled or timed out");
            }
        }
    }

    pub(crate) fn drain_pkg_results(&mut self) {
        let mut ready = Vec::new();
        while let Ok(res) = self.pkg_rx.try_recv() {
            if !matches!(res, PkgResult::List { cid: None, .. }) {
                self.pkg_in_flight = self.pkg_in_flight.saturating_sub(1);
            }
            ready.push(res);
        }
        for res in ready {
            self.apply_pkg_result(res);
        }
    }
}
