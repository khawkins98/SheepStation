//! Host `$NS_UNCLASSIC_DIR/uc3` server, `uc.mux` event loop, and backpressure-safe queue drainage.

use super::catalog::{
    valid_http_url, valid_inbox_put, ApprovalDecision, PendingApproval, PkgJob, PkgResult,
};
use super::session::RfbSession;
use super::{
    MAX_CLIENTS, MAX_CLIENT_IN_BYTES, MAX_CLIENT_OUT_BYTES, MAX_MUX_IN_BYTES, MAX_MUX_OUT_BYTES,
    MAX_TOTAL_OUT_BYTES,
};
use crate::pkgd::{CreatorRegistry, GuestManifest, PkgdClient};
use crate::protocol::{
    pack_host_msg, pack_mux_frame, parse_open_payload, peek_mux_frame, pop_host_msg, valid_app_id,
    MuxFrame, OpenReq, UC3H_CLOSE, UC3H_CLOSED, UC3H_FRAME, UC3H_INBOX_PUT, UC3H_INSTALL_REQ,
    UC3H_LIST, UC3H_OPEN, UC3H_OPEN_URL, UC3_ACTION_INBOX_PUT, UC3_ACTION_OPEN_URL,
    UC3_CLOSE_APP_FAILED, UC3_CLOSE_ERROR, UC3_CLOSE_TRANSPORT_EOF, UC3_MAX_SESSIONS,
    UC3_MUX_ACTION, UC3_MUX_CLOSE, UC3_MUX_DATA, UC3_MUX_ERROR, UC3_MUX_MAX_PAYLOAD, UC3_MUX_OPEN,
    UC3_MUX_QUARANTINED, UC3_MUX_READY, UC3_MUX_RESET_ACK,
};
use std::collections::{BTreeMap, HashMap, VecDeque};
use std::fs;
use std::io::{ErrorKind, Read, Write};
use std::os::unix::io::AsRawFd;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{self, Receiver, Sender};
use std::sync::Arc;
use std::time::{Duration, Instant};

pub(crate) struct ClientConn {
    pub(crate) stream: UnixStream,
    pub(crate) in_buf: Vec<u8>,
    pub(crate) out_buf: VecDeque<Vec<u8>>,
    pub(crate) out_head_off: usize,
    pub(crate) out_bytes: usize,
    pub(crate) channel_id: Option<u16>,
    pub(crate) epoch: u32,
    pub(crate) rfb: Option<RfbSession>,
    pub(crate) pending_open: bool,
    pub(crate) close_after_flush: bool,
}

impl ClientConn {
    fn new(stream: UnixStream) -> Self {
        let _ = stream.set_nonblocking(true);
        Self {
            stream,
            in_buf: Vec::new(),
            out_buf: VecDeque::new(),
            out_head_off: 0,
            out_bytes: 0,
            channel_id: None,
            epoch: 0,
            rfb: None,
            pending_open: false,
            close_after_flush: false,
        }
    }

    pub(crate) fn queue_msg(&mut self, pkt: Vec<u8>) {
        self.out_bytes += pkt.len();
        self.out_buf.push_back(pkt);
    }
}

pub struct SupervisorConfig {
    pub state_dir: PathBuf,
    pub auto_approve_install: bool,
    pub approval_channel: bool,
    pub manifest: GuestManifest,
}

pub struct MuxSupervisor {
    listener: UnixListener,
    mux_stream: UnixStream,
    pub(crate) cfg: SupervisorConfig,
    pub(crate) creators: CreatorRegistry,

    pub(crate) pkg_tx: Sender<PkgJob>,
    pub(crate) pkg_rx: Receiver<PkgResult>,
    pub(crate) pkg_in_flight: usize,
    pub(crate) manifest_synced: bool,
    pub(crate) bg_sync_in_flight: bool,
    pub(crate) pending_opens: Vec<(usize, OpenReq)>,
    pub(crate) print_active: Option<Arc<AtomicBool>>,

    pub(crate) approval_rx: Option<Receiver<ApprovalDecision>>,
    pub(crate) pending_approval: Option<PendingApproval>,
    pub(crate) next_approval_id: u64,
    pub(crate) approval_sink: Box<dyn FnMut(&str)>,

    mux_in: Vec<u8>,
    mux_in_off: usize,
    mux_read_buf: Vec<u8>,
    pub(crate) mux_out: VecDeque<Vec<u8>>,
    mux_out_off: usize,
    mux_out_bytes: usize,
    mux_overflow: bool,

    pub(crate) clients: BTreeMap<usize, ClientConn>,
    next_cid: usize,
    chan_owner: HashMap<u16, usize>,
    next_epoch: HashMap<u16, u32>,
    quarantined: HashMap<u16, bool>,
    pub(crate) total_out_bytes: usize,
    pub(crate) aggregate_fb_bytes: usize,
}

#[inline]
fn host_msg_type(pkt: &[u8]) -> Option<u16> {
    if pkt.len() >= 2 {
        Some(u16::from_be_bytes([pkt[0], pkt[1]]))
    } else {
        None
    }
}

#[inline]
fn frame_msg_rev(pkt: &[u8]) -> Option<u32> {
    if host_msg_type(pkt) == Some(UC3H_FRAME) && pkt.len() >= 12 {
        Some(u32::from_be_bytes([pkt[8], pkt[9], pkt[10], pkt[11]]))
    } else {
        None
    }
}

impl MuxSupervisor {
    pub fn new(
        listener: UnixListener,
        mux_stream: UnixStream,
        pkg_sock: PathBuf,
        cfg: SupervisorConfig,
    ) -> Result<Self, String> {
        let _ = listener.set_nonblocking(true);
        let _ = mux_stream.set_nonblocking(true);
        let creators = CreatorRegistry::load_or_default(&cfg.state_dir.join("creators.json"));
        let (job_tx, job_rx) = mpsc::channel::<PkgJob>();
        let (res_tx, res_rx) = mpsc::channel::<PkgResult>();
        std::thread::Builder::new()
            .name("uc-pkgd-worker".into())
            .spawn(move || {
                while let Ok(job) = job_rx.recv() {
                    match job {
                        PkgJob::List { cid } => {
                            let mut pkg = PkgdClient::new(&pkg_sock, Duration::from_secs(10));
                            let installed = pkg.list_installed();
                            if res_tx.send(PkgResult::List { cid, installed }).is_err() {
                                break;
                            }
                        }
                        PkgJob::Install {
                            cid,
                            op_kind,
                            flatpak_id,
                        } => {
                            let mut pkg = PkgdClient::new(&pkg_sock, Duration::from_secs(600));
                            let res = if op_kind == 1 {
                                pkg.install(&flatpak_id)
                                    .map(|(aid, ic)| Some((aid, Box::new(ic))))
                            } else {
                                pkg.uninstall(&flatpak_id).map(|()| None)
                            };
                            if res_tx
                                .send(PkgResult::Install {
                                    cid,
                                    op_kind,
                                    flatpak_id,
                                    res,
                                })
                                .is_err()
                            {
                                break;
                            }
                        }
                    }
                }
            })
            .map_err(|e| format!("spawn uc-pkgd worker: {e}"))?;
        Ok(Self {
            listener,
            mux_stream,
            cfg,
            creators,
            pkg_tx: job_tx,
            pkg_rx: res_rx,
            pkg_in_flight: 0,
            manifest_synced: false,
            bg_sync_in_flight: false,
            pending_opens: Vec::new(),
            print_active: None,
            approval_rx: None,
            pending_approval: None,
            next_approval_id: 1,
            approval_sink: Box::new(|line: &str| {
                let mut out = std::io::stdout().lock();
                let _ = writeln!(out, "{line}");
                let _ = out.flush();
            }),
            mux_in: Vec::new(),
            mux_in_off: 0,
            mux_read_buf: vec![0u8; 256 * 1024],
            mux_out: VecDeque::new(),
            mux_out_off: 0,
            mux_out_bytes: 0,
            mux_overflow: false,
            clients: BTreeMap::new(),
            next_cid: 1,
            chan_owner: HashMap::new(),
            next_epoch: HashMap::new(),
            quarantined: HashMap::new(),
            total_out_bytes: 0,
            aggregate_fb_bytes: 0,
        })
    }

    pub(crate) fn queue_mux(&mut self, frame: MuxFrame) {
        let raw = pack_mux_frame(frame.channel_id, frame.epoch, frame.flags, &frame.payload);
        if self.mux_out_bytes.saturating_add(raw.len()) > MAX_MUX_OUT_BYTES {
            self.mux_overflow = true;
            return;
        }
        self.mux_out_bytes += raw.len();
        self.mux_out.push_back(raw);
    }

    pub(crate) fn queue_client_msg(&mut self, cid: usize, pkt: Vec<u8>) -> bool {
        if self.total_out_bytes.saturating_add(pkt.len()) > MAX_TOTAL_OUT_BYTES {
            return false;
        }
        let Some(c) = self.clients.get_mut(&cid) else {
            return false;
        };
        if c.out_bytes.saturating_add(pkt.len()) > MAX_CLIENT_OUT_BYTES {
            return false;
        }
        self.total_out_bytes += pkt.len();
        c.queue_msg(pkt);
        true
    }

    fn alloc_channel(&mut self) -> Option<(u16, u32)> {
        for ch in 1..=(UC3_MAX_SESSIONS as u16) {
            if !self.chan_owner.contains_key(&ch)
                && !self.quarantined.get(&ch).copied().unwrap_or(false)
            {
                let ep = self.next_epoch.get(&ch).copied().unwrap_or(0) + 1;
                self.next_epoch.insert(ch, ep);
                return Some((ch, ep));
            }
        }
        None
    }

    pub fn set_approval_rx(&mut self, rx: Receiver<ApprovalDecision>) {
        self.approval_rx = Some(rx);
    }

    pub fn take_approval_rx(&mut self) -> Option<Receiver<ApprovalDecision>> {
        self.approval_rx.take()
    }

    pub fn set_print_activity(&mut self, flag: Arc<AtomicBool>) {
        self.print_active = Some(flag);
    }

    /// Adopt a client stream accepted before this `MuxSupervisor` started (used by `--lazy`).
    pub fn adopt_client(&mut self, stream: UnixStream) {
        if self.clients.len() < MAX_CLIENTS {
            let cid = self.next_cid;
            self.next_cid += 1;
            self.clients.insert(cid, ClientConn::new(stream));
        }
    }

    /// True while at least one graphical session, pending open, buffered client I/O,
    /// mux relay queue, package RPC, approval prompt, or print job is active.
    /// Idle control-only clients with drained buffers do not block idle shutdown.
    pub fn has_activity(&self) -> bool {
        let has_active_client = self.clients.values().any(|c| {
            c.rfb.is_some()
                || c.pending_open
                || !c.in_buf.is_empty()
                || !c.out_buf.is_empty()
        });
        let print_busy = self
            .print_active
            .as_ref()
            .is_some_and(|flag| flag.load(Ordering::Relaxed));
        has_active_client
            || !self.pending_opens.is_empty()
            || !self.mux_out.is_empty()
            || self.pkg_in_flight > 0
            || self.pending_approval.is_some()
            || print_busy
    }

    pub(crate) fn flush_pending_opens(&mut self) {
        let pending = std::mem::take(&mut self.pending_opens);
        for (cid, open) in pending {
            self.complete_open(cid, open);
        }
    }

    fn complete_open(&mut self, cid: usize, open: OpenReq) {
        let Some(c) = self.clients.get_mut(&cid) else {
            return;
        };
        c.pending_open = false;
        if c.rfb.is_some() || c.close_after_flush {
            self.drop_client(cid, UC3_CLOSE_ERROR);
            return;
        }
        if !valid_app_id(&open.app_id) || !self.cfg.manifest.apps.contains_key(&open.app_id) {
            self.drop_client(cid, UC3_CLOSE_ERROR);
            return;
        }
        let Some((ch, ep)) = self.alloc_channel() else {
            self.drop_client(cid, UC3_CLOSE_ERROR);
            return;
        };
        let app_id = open.app_id.clone();
        let w = open.width;
        let h = open.height;
        let mut rfb = RfbSession::new(ch, ep, open);
        rfb.set_shm_dir(Some(self.cfg.state_dir.clone()));
        let has_buffered = if let Some(c) = self.clients.get_mut(&cid) {
            c.channel_id = Some(ch);
            c.epoch = ep;
            c.rfb = Some(rfb);
            !c.in_buf.is_empty()
        } else {
            false
        };
        self.chan_owner.insert(ch, cid);
        let open_payload = format!("{app_id}\0{w}x{h}").into_bytes();
        self.queue_mux(MuxFrame {
            channel_id: ch,
            epoch: ep,
            flags: UC3_MUX_OPEN,
            payload: open_payload,
        });
        if has_buffered {
            self.process_client_msgs(cid);
        }
    }

    pub(crate) fn process_client_msgs(&mut self, cid: usize) {
        loop {
            let parsed = {
                let Some(c) = self.clients.get_mut(&cid) else {
                    return;
                };
                if c.close_after_flush || c.pending_open {
                    return;
                }
                match pop_host_msg(&mut c.in_buf) {
                    Ok(Some(m)) => m,
                    Ok(None) => return,
                    Err(_) => {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                }
            };
            match parsed.msg_type {
                UC3H_LIST => {
                    self.handle_list(cid);
                }
                UC3H_INSTALL_REQ => {
                    self.handle_install_req(cid, &parsed.payload);
                }
                UC3H_OPEN => {
                    if self
                        .clients
                        .get(&cid)
                        .is_some_and(|c| c.rfb.is_some() || c.pending_open)
                    {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                    let Ok(open) = parse_open_payload(&parsed.payload) else {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    };
                    if !valid_app_id(&open.app_id) {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                    if !self.cfg.manifest.apps.contains_key(&open.app_id) {
                        if !self.manifest_synced {
                            if let Some(c) = self.clients.get_mut(&cid) {
                                c.pending_open = true;
                            }
                            self.pending_opens.push((cid, open));
                            self.trigger_manifest_sync();
                            return;
                        }
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                    self.complete_open(cid, open);
                }
                UC3H_OPEN_URL => {
                    let Some((ch, ep)) = self.clients.get(&cid).and_then(|c| {
                        c.rfb
                            .as_ref()
                            .and_then(|_| c.channel_id.map(|ch| (ch, c.epoch)))
                    }) else {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    };
                    if !valid_http_url(&parsed.payload) {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                    let mut action = Vec::with_capacity(1 + parsed.payload.len());
                    action.push(UC3_ACTION_OPEN_URL);
                    action.extend_from_slice(&parsed.payload);
                    self.queue_mux(MuxFrame {
                        channel_id: ch,
                        epoch: ep,
                        flags: UC3_MUX_ACTION,
                        payload: action,
                    });
                    if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                        rfb.wake_interactive();
                    }
                    self.drain_rfb_queues(cid);
                }
                UC3H_INBOX_PUT => {
                    let Some((ch, ep)) = self.clients.get(&cid).and_then(|c| {
                        c.rfb
                            .as_ref()
                            .and_then(|_| c.channel_id.map(|ch| (ch, c.epoch)))
                    }) else {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    };
                    if !valid_inbox_put(&parsed.payload) {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                    let mut action = Vec::with_capacity(1 + parsed.payload.len());
                    action.push(UC3_ACTION_INBOX_PUT);
                    action.extend_from_slice(&parsed.payload);
                    self.queue_mux(MuxFrame {
                        channel_id: ch,
                        epoch: ep,
                        flags: UC3_MUX_ACTION,
                        payload: action,
                    });
                    if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                        rfb.wake_interactive();
                    }
                    self.drain_rfb_queues(cid);
                }
                _ => {
                    let close_req = parsed.msg_type == UC3H_CLOSE;
                    let ok = if let Some(c) = self.clients.get_mut(&cid) {
                        if let Some(rfb) = c.rfb.as_mut() {
                            rfb.handle_uc3(parsed).is_ok()
                        } else {
                            false
                        }
                    } else {
                        false
                    };
                    if !ok {
                        self.drop_client(cid, UC3_CLOSE_ERROR);
                        return;
                    }
                    self.drain_rfb_queues(cid);
                    if close_req {
                        self.drop_client(cid, 0);
                        return;
                    }
                }
            }
        }
    }

    /// Evict older unsent complete `UC3H_FRAME` packets from client `cid`'s output
    /// queue (never touching a partially-written head packet) until `need_bytes`
    /// fits or no unsent frames remain. Returns `(evicted_any, evicted_pending_rev)`.
    fn evict_unsent_frames_for_space(
        &mut self,
        cid: usize,
        need_bytes: usize,
    ) -> (bool, Option<u32>) {
        let Some(c) = self.clients.get_mut(&cid) else {
            return (false, None);
        };
        let pending_rev = c.rfb.as_ref().and_then(|r| r.pending_credit_rev);
        let start_idx = if c.out_head_off > 0 { 1 } else { 0 };
        let mut evicted_any = false;
        let mut evicted_pending = None;

        let mut i = start_idx;
        while i < c.out_buf.len()
            && (self.total_out_bytes.saturating_add(need_bytes) > MAX_TOTAL_OUT_BYTES
                || c.out_bytes.saturating_add(need_bytes) > MAX_CLIENT_OUT_BYTES)
        {
            if let Some(rev) = frame_msg_rev(&c.out_buf[i]) {
                if let Some(removed) = c.out_buf.remove(i) {
                    c.out_bytes = c.out_bytes.saturating_sub(removed.len());
                    self.total_out_bytes = self.total_out_bytes.saturating_sub(removed.len());
                    evicted_any = true;
                    if pending_rev == Some(rev) {
                        evicted_pending = Some(rev);
                    }
                    continue;
                }
            }
            i += 1;
        }
        (evicted_any, evicted_pending)
    }

    pub(crate) fn drain_rfb_queues(&mut self, cid: usize) {
        let mut to_mux = Vec::new();
        let mut to_uc3 = Vec::new();
        if let Some(c) = self.clients.get_mut(&cid) {
            if let Some(rfb) = c.rfb.as_mut() {
                while let Some(raw) = rfb.out_mux.pop_front() {
                    let mut off = 0;
                    while off < raw.len() {
                        let end = (off + UC3_MUX_MAX_PAYLOAD).min(raw.len());
                        to_mux.push(MuxFrame {
                            channel_id: rfb.channel_id,
                            epoch: rfb.epoch,
                            flags: UC3_MUX_DATA,
                            payload: raw[off..end].to_vec(),
                        });
                        off = end;
                    }
                }
                while let Some(msg) = rfb.out_uc3.pop_front() {
                    to_uc3.push(msg);
                }
            }
        }
        for f in to_mux {
            self.queue_mux(f);
        }
        for m in to_uc3 {
            let msg_len = m.len();
            let frame_rev = frame_msg_rev(&m);
            let fits_now = self.total_out_bytes.saturating_add(msg_len) <= MAX_TOTAL_OUT_BYTES
                && self
                    .clients
                    .get(&cid)
                    .is_some_and(|c| c.out_bytes.saturating_add(msg_len) <= MAX_CLIENT_OUT_BYTES);
            if fits_now {
                if let Some(c) = self.clients.get_mut(&cid) {
                    self.total_out_bytes += msg_len;
                    c.queue_msg(m);
                }
                continue;
            }

            let (evicted_any, evicted_pending) = self.evict_unsent_frames_for_space(cid, msg_len);
            let fits_after_evict = self.total_out_bytes.saturating_add(msg_len)
                <= MAX_TOTAL_OUT_BYTES
                && self
                    .clients
                    .get(&cid)
                    .is_some_and(|c| c.out_bytes.saturating_add(msg_len) <= MAX_CLIENT_OUT_BYTES);
            if fits_after_evict {
                if let Some(c) = self.clients.get_mut(&cid) {
                    self.total_out_bytes += msg_len;
                    c.queue_msg(m);
                    if let Some(rfb) = c.rfb.as_mut() {
                        if frame_rev.is_some() {
                            if evicted_any {
                                // Coalesced an older unsent frame; mark dirty_full so the
                                // next credit cycle refreshes any rects that frame carried.
                                rfb.dirty_full = true;
                            }
                        } else if evicted_pending.is_some() {
                            rfb.on_frame_dropped_for_backpressure(evicted_pending);
                        }
                    }
                }
            } else if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                if frame_rev.is_some() {
                    rfb.on_frame_dropped_for_backpressure(frame_rev);
                } else if evicted_pending.is_some() {
                    rfb.on_frame_dropped_for_backpressure(evicted_pending);
                }
            }
        }
    }

    pub(crate) fn pump_backpressure_retries(&mut self) {
        if self.total_out_bytes >= MAX_TOTAL_OUT_BYTES {
            return;
        }
        let retry_cids: Vec<usize> = self
            .clients
            .iter()
            .filter_map(|(&cid, c)| {
                if c.out_bytes < MAX_CLIENT_OUT_BYTES
                    && c.rfb.as_ref().is_some_and(|r| r.frame_backpressure_retry)
                {
                    Some(cid)
                } else {
                    None
                }
            })
            .collect();
        for cid in retry_cids {
            if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                rfb.frame_backpressure_retry = false;
                rfb.next_update_at = None;
                rfb.maybe_emit_frame();
                rfb.maybe_request_update();
            }
            self.drain_rfb_queues(cid);
        }
    }

    fn drop_client(&mut self, cid: usize, close_reason: u32) {
        self.pending_opens.retain(|(c, _)| *c != cid);
        let Some(mut c) = self.clients.remove(&cid) else {
            return;
        };
        self.total_out_bytes = self.total_out_bytes.saturating_sub(c.out_bytes);
        if let Some(rfb) = c.rfb.take() {
            self.aggregate_fb_bytes = self.aggregate_fb_bytes.saturating_sub(rfb.total_fb_bytes);
        }
        if let Some(ch) = c.channel_id {
            self.chan_owner.remove(&ch);
            self.queue_mux(MuxFrame {
                channel_id: ch,
                epoch: c.epoch,
                flags: UC3_MUX_CLOSE,
                payload: Vec::new(),
            });
        }
        let _ = close_reason;
    }

    fn handle_mux_frame_parts(
        &mut self,
        channel_id: u16,
        epoch: u32,
        flags: u16,
        payload: &[u8],
    ) {
        if channel_id == 0 {
            return;
        }
        if (flags & UC3_MUX_QUARANTINED) != 0 {
            self.quarantined.insert(channel_id, true);
        }
        let Some(&cid) = self.chan_owner.get(&channel_id) else {
            return;
        };
        let Some(c) = self.clients.get(&cid) else {
            return;
        };
        if c.epoch != epoch {
            return;
        }
        if (flags & UC3_MUX_READY) != 0 {
            if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                rfb.feed_mux_ready();
            }
        }
        if (flags & UC3_MUX_DATA) != 0 && !payload.is_empty() {
            let mut agg = self.aggregate_fb_bytes;
            let res = if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                rfb.feed_rfb_bytes(payload, &mut agg)
            } else {
                Ok(())
            };
            self.aggregate_fb_bytes = agg;
            if res.is_err() {
                self.close_client_with_reason(cid, UC3_CLOSE_ERROR);
                return;
            }
            self.drain_rfb_queues(cid);
        }
        if (flags & (UC3_MUX_CLOSE | UC3_MUX_ERROR | UC3_MUX_RESET_ACK)) != 0 {
            let reason = if (flags & UC3_MUX_ERROR) != 0 {
                eprintln!(
                    "uc-mux error ch={channel_id} epoch={epoch}: {}",
                    String::from_utf8_lossy(payload)
                );
                UC3_CLOSE_ERROR
            } else if payload.len() == 4 {
                u32::from_be_bytes([payload[0], payload[1], payload[2], payload[3]])
            } else {
                UC3_CLOSE_APP_FAILED
            };
            self.close_client_with_reason(cid, reason);
        }
    }

    pub(super) fn close_client_with_reason(&mut self, cid: usize, reason: u32) {
        if let Some(c) = self.clients.get_mut(&cid) {
            if let Some(ch) = c.channel_id.take() {
                self.chan_owner.remove(&ch);
            }
            if let Some(rfb) = c.rfb.take() {
                self.aggregate_fb_bytes =
                    self.aggregate_fb_bytes.saturating_sub(rfb.total_fb_bytes);
            }
            c.close_after_flush = true;
        }
        let queued =
            self.queue_client_msg(cid, pack_host_msg(UC3H_CLOSED, 0, &reason.to_be_bytes()));
        // If queuing failed (e.g., global out_buf cap) and nothing remains to flush,
        // `close_after_flush` would never arm POLLOUT; drop the client immediately.
        if !queued && self.clients.get(&cid).is_some_and(|c| c.out_buf.is_empty()) {
            self.clients.remove(&cid);
        }
    }

    fn pump_rfb_timers(&mut self) {
        let now = Instant::now();
        let due_cids: Vec<usize> = self
            .clients
            .iter()
            .filter_map(|(&cid, c)| {
                c.rfb
                    .as_ref()
                    .filter(|r| r.next_update_at.is_some_and(|at| at <= now))
                    .map(|_| cid)
            })
            .collect();
        for cid in due_cids {
            if let Some(rfb) = self.clients.get_mut(&cid).and_then(|c| c.rfb.as_mut()) {
                if rfb.frame_backpressure_retry {
                    rfb.frame_backpressure_retry = false;
                    rfb.next_update_at = None;
                    rfb.maybe_emit_frame();
                }
                rfb.maybe_request_update();
            }
            self.drain_rfb_queues(cid);
        }
    }

    /// Run one bounded poll tick; returns `Err` on fatal `uc.mux` EOF/protocol failure.
    pub fn step(&mut self, timeout_ms: i32) -> Result<(), String> {
        self.poll_approval();
        self.drain_pkg_results();
        self.pump_rfb_timers();
        if self.mux_overflow {
            return Err("uc.mux tx queue overflow".into());
        }
        let mut fds = Vec::with_capacity(2 + self.clients.len());
        fds.push(libc::pollfd {
            fd: self.listener.as_raw_fd(),
            events: libc::POLLIN,
            revents: 0,
        });
        let mux_events = libc::POLLIN
            | if self.mux_out.is_empty() {
                0
            } else {
                libc::POLLOUT
            };
        fds.push(libc::pollfd {
            fd: self.mux_stream.as_raw_fd(),
            events: mux_events,
            revents: 0,
        });
        let cids: Vec<usize> = self.clients.keys().copied().collect();
        for &cid in &cids {
            let c = &self.clients[&cid];
            let ev = libc::POLLIN
                | if c.out_buf.is_empty() {
                    0
                } else {
                    libc::POLLOUT
                };
            fds.push(libc::pollfd {
                fd: c.stream.as_raw_fd(),
                events: ev,
                revents: 0,
            });
        }

        let mut eff_timeout = if self.pkg_in_flight > 0
            || self.bg_sync_in_flight
            || !self.pending_opens.is_empty()
            || self.pending_approval.is_some()
        {
            timeout_ms.min(50)
        } else {
            timeout_ms
        };
        let now = Instant::now();
        for c in self.clients.values() {
            if let Some(at) = c.rfb.as_ref().and_then(|r| r.next_update_at) {
                let wait_ms = at.saturating_duration_since(now).as_millis();
                let clamped = if wait_ms == 0 {
                    1
                } else {
                    wait_ms.min(i32::MAX as u128) as i32
                };
                eff_timeout = eff_timeout.min(clamped);
            }
        }
        let rc = unsafe { libc::poll(fds.as_mut_ptr(), fds.len() as libc::nfds_t, eff_timeout) };
        if rc < 0 {
            let err = std::io::Error::last_os_error();
            if err.kind() == ErrorKind::Interrupted {
                return Ok(());
            }
            return Err(format!("poll failed: {err}"));
        }

        if (fds[0].revents & libc::POLLIN) != 0 {
            loop {
                match self.listener.accept() {
                    Ok((stream, _)) => {
                        if self.clients.len() < MAX_CLIENTS {
                            let cid = self.next_cid;
                            self.next_cid += 1;
                            self.clients.insert(cid, ClientConn::new(stream));
                        }
                    }
                    Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                    Err(e) => return Err(format!("accept uc3: {e}")),
                }
            }
        }

        if (fds[1].revents & (libc::POLLIN | libc::POLLHUP | libc::POLLERR)) != 0 {
            let mut mux_buf = std::mem::take(&mut self.mux_in);
            let mut read_buf = std::mem::take(&mut self.mux_read_buf);
            if read_buf.is_empty() {
                read_buf.resize(256 * 1024, 0);
            }
            let mut off = self.mux_in_off;
            let res: Result<(), String> = loop {
                match self.mux_stream.read(&mut read_buf) {
                    Ok(0) => break Err("uc.mux closed".into()),
                    Ok(n) => {
                        let unread = mux_buf.len().saturating_sub(off);
                        if unread.saturating_add(n) > MAX_MUX_IN_BYTES {
                            break Err("uc.mux rx buffer overflow".into());
                        }
                        if off >= mux_buf.len() {
                            mux_buf.clear();
                            off = 0;
                        } else if off >= 262_144 && off * 2 >= mux_buf.len() {
                            mux_buf.drain(..off);
                            off = 0;
                        }
                        mux_buf.extend_from_slice(&read_buf[..n]);
                        let mut parse_err: Option<String> = None;
                        loop {
                            match peek_mux_frame(&mux_buf[off..]) {
                                Ok(Some(frame)) => {
                                    self.handle_mux_frame_parts(
                                        frame.channel_id,
                                        frame.epoch,
                                        frame.flags,
                                        frame.payload,
                                    );
                                    off += frame.total_len;
                                }
                                Ok(None) => break,
                                Err(e) => {
                                    parse_err = Some(e.to_string());
                                    break;
                                }
                            }
                        }
                        if let Some(err) = parse_err {
                            break Err(err);
                        }
                        if off >= mux_buf.len() {
                            mux_buf.clear();
                            off = 0;
                        }
                    }
                    Err(e) if e.kind() == ErrorKind::WouldBlock => break Ok(()),
                    Err(e) if e.kind() == ErrorKind::Interrupted => continue,
                    Err(e) => break Err(format!("read uc.mux: {e}")),
                }
            };
            self.mux_in = mux_buf;
            self.mux_in_off = off;
            self.mux_read_buf = read_buf;
            res?;
        }
        if (fds[1].revents & libc::POLLOUT) != 0 {
            while let Some(front) = self.mux_out.front() {
                match self.mux_stream.write(&front[self.mux_out_off..]) {
                    Ok(0) => return Err("uc.mux short write".into()),
                    Ok(n) => {
                        self.mux_out_off += n;
                        if self.mux_out_off >= front.len() {
                            self.mux_out_bytes = self.mux_out_bytes.saturating_sub(front.len());
                            self.mux_out.pop_front();
                            self.mux_out_off = 0;
                        }
                    }
                    Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                    Err(e) if e.kind() == ErrorKind::Interrupted => continue,
                    Err(e) => return Err(format!("write uc.mux: {e}")),
                }
            }
        }

        let mut freed_out_bytes = false;
        for (idx, &cid) in cids.iter().enumerate() {
            let revents = fds[2 + idx].revents;
            if (revents & libc::POLLIN) != 0 {
                let mut eof_or_err = false;
                let mut tmp = [0u8; 32768];
                if let Some(c) = self.clients.get_mut(&cid) {
                    loop {
                        match c.stream.read(&mut tmp) {
                            Ok(0) => {
                                eof_or_err = true;
                                break;
                            }
                            Ok(n) => {
                                if c.in_buf.len() + n > MAX_CLIENT_IN_BYTES {
                                    eof_or_err = true;
                                    break;
                                }
                                c.in_buf.extend_from_slice(&tmp[..n]);
                            }
                            Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                            Err(e) if e.kind() == ErrorKind::Interrupted => continue,
                            Err(_) => {
                                eof_or_err = true;
                                break;
                            }
                        }
                    }
                }
                if eof_or_err {
                    self.drop_client(cid, UC3_CLOSE_TRANSPORT_EOF);
                    freed_out_bytes = true;
                    continue;
                }
                self.process_client_msgs(cid);
            }
            if (revents & libc::POLLOUT) != 0 {
                let mut drop_done = false;
                if let Some(c) = self.clients.get_mut(&cid) {
                    while let Some(front) = c.out_buf.front() {
                        match c.stream.write(&front[c.out_head_off..]) {
                            Ok(0) => {
                                drop_done = true;
                                break;
                            }
                            Ok(n) => {
                                c.out_head_off += n;
                                if c.out_head_off >= front.len() {
                                    c.out_bytes = c.out_bytes.saturating_sub(front.len());
                                    self.total_out_bytes =
                                        self.total_out_bytes.saturating_sub(front.len());
                                    c.out_buf.pop_front();
                                    c.out_head_off = 0;
                                    freed_out_bytes = true;
                                }
                            }
                            Err(e) if e.kind() == ErrorKind::WouldBlock => break,
                            Err(e) if e.kind() == ErrorKind::Interrupted => continue,
                            Err(_) => {
                                drop_done = true;
                                break;
                            }
                        }
                    }
                    if c.close_after_flush && c.out_buf.is_empty() {
                        drop_done = true;
                    }
                }
                if drop_done {
                    self.drop_client(cid, UC3_CLOSE_TRANSPORT_EOF);
                    freed_out_bytes = true;
                }
            }
        }
        if freed_out_bytes {
            self.pump_backpressure_retries();
        }
        self.poll_approval();
        self.drain_pkg_results();
        if self.mux_overflow {
            return Err("uc.mux tx queue overflow".into());
        }
        Ok(())
    }
}

pub fn bind_uc3_listener(runtime_dir: &Path) -> Result<(PathBuf, UnixListener), String> {
    fs::create_dir_all(runtime_dir)
        .map_err(|e| format!("create runtime dir {}: {e}", runtime_dir.display()))?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let _ = fs::set_permissions(runtime_dir, fs::Permissions::from_mode(0o700));
    }
    let sock_path = runtime_dir.join("uc3");
    let _ = fs::remove_file(&sock_path);
    let ln = UnixListener::bind(&sock_path)
        .map_err(|e| format!("bind {}: {e}", sock_path.display()))?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        let _ = fs::set_permissions(&sock_path, fs::Permissions::from_mode(0o600));
    }
    Ok((sock_path, ln))
}
