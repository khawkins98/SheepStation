use super::catalog::{
    classify_app_caps, valid_flatpak_id, valid_http_url, valid_inbox_put, ApprovalDecision,
    PkgResult, CURATED_FLATHUB, UC_PROF_CAP_BROWSER, UC_PROF_CAP_DOCUMENT, UC_PROF_CAP_NONE,
};
use super::codec::{
    RFB_C2S_FB_UPDATE_REQ, RFB_C2S_SET_DESKTOP_SIZE, RFB_ENC_COPYRECT,
    RFB_ENC_EXTENDED_DESKTOP_SIZE, RFB_ENC_RAW, RFB_S2C_FB_UPDATE, RFB_S2C_SERVER_CUT_TEXT,
};
use super::server::{bind_uc3_listener, MuxSupervisor, SupervisorConfig};
use super::session::RfbSession;
use super::{MAX_CLIENT_OUT_BYTES, MAX_TOTAL_OUT_BYTES};
use crate::icons::fallback_classic_suite;
use crate::pkgd::{GuestManifest, InstalledFlatpak, ManifestEntry};
use crate::protocol::{
    pack_host_msg, peek_mux_frame, HostMsg, OpenReq, UC3H_CLIP_ARM_COPY, UC3H_CLIP_DATA,
    UC3H_FOCUS, UC3H_FRAME, UC3H_FRAME_DEPTH16, UC3H_FRAME_FULL, UC3H_FRAME_SHM, UC3H_INBOX_PUT,
    UC3H_INPUT, UC3H_LIST_REPLY, UC3H_OPEN, UC3H_OPEN_URL, UC3H_PRESENT, UC3H_RESIZE,
    UC3_ACTION_INBOX_PUT, UC3_ACTION_OPEN_URL, UC3_INPUT_POINTER_MOVE, UC3_MUX_ACTION,
    UC3_MUX_OPEN,
};
use crate::tight::RFB_ENC_TIGHT;
use std::collections::BTreeMap;
use std::fs;
use std::io::{BufRead, BufReader, Write};
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{mpsc, Arc};
use std::time::{Duration, Instant};

fn make_open_payload(app_id: &str, w: u16, h: u16) -> Vec<u8> {
    let ab = app_id.as_bytes();
    let mut op = vec![0u8; 14 + ab.len()];
    op[0..4].copy_from_slice(&1u32.to_be_bytes());
    op[4..8].copy_from_slice(&1u32.to_be_bytes());
    op[8..10].copy_from_slice(&w.to_be_bytes());
    op[10..12].copy_from_slice(&h.to_be_bytes());
    op[12] = 32;
    op[13] = ab.len() as u8;
    op[14..].copy_from_slice(ab);
    op
}

#[test]
fn rfb_handshake_frame_and_clipboard_quarantine() {
    let mut manifest = GuestManifest {
        apps: BTreeMap::new(),
    };
    manifest
        .apps
        .insert("geany".into(), ManifestEntry { flatpak_id: None });
    let state_dir = std::env::temp_dir().join(format!("uc-rfb-test-{}", std::process::id()));
    let _ = fs::remove_dir_all(&state_dir);
    let _ = fs::create_dir_all(&state_dir);
    let open = OpenReq {
        width: 64,
        height: 64,
        depth: 32,
        app_id: "geany".into(),
    };
    let mut sess = RfbSession::new(1, 1, open);
    let mut agg = 0usize;

    // 1. Version + SecTypes(None=1) + SecResult(0) + ServerInit(64x64)
    sess.feed_rfb_bytes(b"RFB 003.008\n", &mut agg).unwrap();
    assert_eq!(sess.out_mux.pop_front().unwrap(), b"RFB 003.008\n");
    sess.feed_rfb_bytes(&[1, 1], &mut agg).unwrap();
    assert_eq!(sess.out_mux.pop_front().unwrap(), vec![1]);
    sess.feed_rfb_bytes(&[0, 0, 0, 0], &mut agg).unwrap();
    assert_eq!(sess.out_mux.pop_front().unwrap(), vec![1]);
    let mut srv_init = vec![0u8; 24 + 4];
    srv_init[0..2].copy_from_slice(&64u16.to_be_bytes());
    srv_init[2..4].copy_from_slice(&64u16.to_be_bytes());
    srv_init[20..24].copy_from_slice(&4u32.to_be_bytes());
    srv_init[24..28].copy_from_slice(b"test");
    sess.feed_rfb_bytes(&srv_init, &mut agg).unwrap();
    assert_eq!(agg, 64 * 64 * 4);

    // 2. Unsolicited ServerCutText must be dropped.
    let mut cut = vec![RFB_S2C_SERVER_CUT_TEXT, 0, 0, 0];
    cut.extend_from_slice(&6u32.to_be_bytes());
    cut.extend_from_slice(b"secret");
    sess.feed_rfb_bytes(&cut, &mut agg).unwrap();
    assert!(sess.out_uc3.is_empty());

    // 3. Armed copy + Focus delivers UC3H_CLIP_DATA once.
    sess.handle_uc3(HostMsg {
        msg_type: UC3H_FOCUS,
        flags: 0,
        payload: vec![1],
    })
    .unwrap();
    sess.handle_uc3(HostMsg {
        msg_type: UC3H_CLIP_ARM_COPY,
        flags: 42,
        payload: Vec::new(),
    })
    .unwrap();
    sess.feed_rfb_bytes(&cut, &mut agg).unwrap();
    let clip_msg = sess.out_uc3.pop_front().unwrap();
    assert_eq!(
        u16::from_be_bytes([clip_msg[0], clip_msg[1]]),
        UC3H_CLIP_DATA
    );
    assert_eq!(u16::from_be_bytes([clip_msg[2], clip_msg[3]]), 42);
    assert_eq!(&clip_msg[8..], b"secret");

    // 4. Raw 1x1 pixel rect [B=1, G=2, R=3, X=0] -> [0xFF, 3, 2, 1].
    let mut fbu = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&1u16.to_be_bytes());
    fbu.extend_from_slice(&1u16.to_be_bytes());
    fbu.extend_from_slice(&RFB_ENC_RAW.to_be_bytes());
    fbu.extend_from_slice(&[1, 2, 3, 0]);
    sess.feed_rfb_bytes(&fbu, &mut agg).unwrap();
    let frame_msg = sess.out_uc3.pop_front().unwrap();
    assert_eq!(u16::from_be_bytes([frame_msg[0], frame_msg[1]]), UC3H_FRAME);
    // Header(8) + rev(4)+fbw(2)+fbh(2)+flags(2)+rects(2) + x,y,w,h(8) = 28 bytes before pixels.
    assert_eq!(&frame_msg[28..32], &[0xFF, 3, 2, 1]);

    // 5. Server-assigned ExtendedDesktopSize screen ID is echoed on SetDesktopSize.
    let mut eds = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
    eds.extend_from_slice(&0u16.to_be_bytes()); // x=0
    eds.extend_from_slice(&0u16.to_be_bytes()); // y=0
    eds.extend_from_slice(&64u16.to_be_bytes());
    eds.extend_from_slice(&64u16.to_be_bytes());
    eds.extend_from_slice(&RFB_ENC_EXTENDED_DESKTOP_SIZE.to_be_bytes());
    eds.extend_from_slice(&[1, 0, 0, 0]); // 1 screen
    eds.extend_from_slice(&0x12345678u32.to_be_bytes()); // screen_id assigned by server
    eds.extend_from_slice(&0u16.to_be_bytes());
    eds.extend_from_slice(&0u16.to_be_bytes());
    eds.extend_from_slice(&64u16.to_be_bytes());
    eds.extend_from_slice(&64u16.to_be_bytes());
    eds.extend_from_slice(&0u32.to_be_bytes());
    sess.feed_rfb_bytes(&eds, &mut agg).unwrap();
    sess.out_mux.clear();
    sess.handle_uc3(HostMsg {
        msg_type: UC3H_RESIZE,
        flags: 3,
        payload: vec![3, 0x20, 2, 0x58, 32, 0], // 800x600
    })
    .unwrap();
    let set_size = sess.out_mux.pop_front().unwrap();
    assert_eq!(set_size[0], RFB_C2S_SET_DESKTOP_SIZE);
    assert_eq!(
        u32::from_be_bytes([set_size[8], set_size[9], set_size[10], set_size[11]]),
        0x12345678
    );

    // 6. MuxSupervisor async PkgResult::List & Install/Uninstall handling.
    let sock_path = state_dir.join("uc3");
    let pkg_sock = state_dir.join("uc.pkg");
    let ln = UnixListener::bind(&sock_path).unwrap();
    let (mux_a, _mux_b) = UnixStream::pair().unwrap();
    let mut apps = BTreeMap::new();
    apps.insert(
        "firefox".to_string(),
        crate::pkgd::ManifestEntry { flatpak_id: None },
    );
    let mut sup = MuxSupervisor::new(
        ln,
        mux_a,
        pkg_sock,
        SupervisorConfig {
            state_dir: state_dir.clone(),
            auto_approve_install: true,
            approval_channel: false,
            manifest: GuestManifest { apps },
        },
    )
    .unwrap();
    let client = UnixStream::connect(&sock_path).unwrap();
    client.set_nonblocking(true).unwrap();
    let _ = sup.step(10);
    assert_eq!(sup.clients.len(), 1);
    let cid = *sup.clients.keys().next().unwrap();

    sup.apply_pkg_result(PkgResult::List {
        cid: Some(cid),
        installed: Ok(Vec::new()),
    });
    let list_pkt = sup
        .clients
        .get_mut(&cid)
        .unwrap()
        .out_buf
        .pop_front()
        .unwrap();
    assert_eq!(
        u16::from_be_bytes([list_pkt[0], list_pkt[1]]),
        UC3H_LIST_REPLY
    );
    let list_count = u16::from_be_bytes([list_pkt[2], list_pkt[3]]);
    assert!(list_count as usize > CURATED_FLATHUB.len());

    sup.apply_pkg_result(PkgResult::Install {
        cid,
        op_kind: 1,
        flatpak_id: "org.example.LongHashApp".into(),
        res: Ok(Some((
            "org.example.hashed_0123".into(),
            Box::new(fallback_classic_suite("hashed")),
        ))),
    });
    assert!(sup.cfg.manifest.apps.contains_key("org.example.hashed_0123"));
    sup.apply_pkg_result(PkgResult::Install {
        cid,
        op_kind: 0,
        flatpak_id: "org.example.LongHashApp".into(),
        res: Ok(None),
    });
    assert!(!sup.cfg.manifest.apps.contains_key("org.example.hashed_0123"));

    let _ = fs::remove_dir_all(&state_dir);
}

#[test]
fn install_approval_channel_enforces_validation_concurrency_deny_timeout_and_approve() {
    assert!(valid_flatpak_id("org.gnome.Calculator"));
    assert!(!valid_flatpak_id("not-reverse-dns"));
    assert!(!valid_flatpak_id("org..gnome.Calc"));
    assert!(!valid_flatpak_id("-bad.gnome.Calc"));

    let state_dir = std::env::temp_dir().join(format!("uc-rfb-approve-{}", std::process::id()));
    let _ = fs::remove_dir_all(&state_dir);
    fs::create_dir_all(&state_dir).unwrap();
    let sock_path = state_dir.join("uc3");
    let pkg_sock = state_dir.join("uc.pkg");
    let ln = UnixListener::bind(&sock_path).unwrap();
    let (mux_a, _mux_b) = UnixStream::pair().unwrap();

    let mut sup = MuxSupervisor::new(
        ln,
        mux_a,
        pkg_sock,
        SupervisorConfig {
            state_dir: state_dir.clone(),
            auto_approve_install: false,
            approval_channel: true,
            manifest: GuestManifest {
                apps: BTreeMap::new(),
            },
        },
    )
    .unwrap();
    let captured = Arc::new(std::sync::Mutex::new(Vec::<String>::new()));
    let cap_ref = Arc::clone(&captured);
    sup.approval_sink = Box::new(move |line| {
        cap_ref.lock().unwrap().push(line.to_string());
    });
    let (app_tx, app_rx) = mpsc::channel();
    sup.set_approval_rx(app_rx);

    let client = UnixStream::connect(&sock_path).unwrap();
    client.set_nonblocking(true).unwrap();
    let _ = sup.step(10);
    let cid = *sup.clients.keys().next().unwrap();

    // 1. Invalid Flatpak ID rejected before issuing APPROVAL_REQ.
    let mut bad_p = vec![1u8, 7u8];
    bad_p.extend_from_slice(b"bad..id");
    sup.handle_install_req(cid, &bad_p);
    let bad_rep = sup
        .clients
        .get_mut(&cid)
        .unwrap()
        .out_buf
        .pop_front()
        .unwrap();
    assert_eq!(u16::from_be_bytes([bad_rep[2], bad_rep[3]]), 2);
    assert!(captured.lock().unwrap().is_empty());

    // 2. Valid install emits APPROVAL_REQ and rejects concurrent second request.
    let fp = b"org.gnome.Calculator";
    let mut req1 = vec![1u8, fp.len() as u8];
    req1.extend_from_slice(fp);
    sup.handle_install_req(cid, &req1);
    sup.handle_install_req(cid, &req1);
    let conc_rep = sup
        .clients
        .get_mut(&cid)
        .unwrap()
        .out_buf
        .pop_front()
        .unwrap();
    assert_eq!(u16::from_be_bytes([conc_rep[2], conc_rep[3]]), 1);
    assert!(conc_rep[11..].starts_with(b"approval already pending"));
    assert_eq!(captured.lock().unwrap().len(), 1);
    let line0 = captured.lock().unwrap()[0].clone();
    assert!(line0.starts_with("APPROVAL_REQ "));
    let v: serde_json::Value =
        serde_json::from_str(line0.strip_prefix("APPROVAL_REQ ").unwrap()).unwrap();
    assert_eq!(v["op"], "install");
    assert_eq!(v["flatpak_id"], "org.gnome.Calculator");
    let id1 = v["id"].as_u64().unwrap();

    // 3. Explicit denial notifies guest and clears pending slot.
    app_tx
        .send(ApprovalDecision {
            id: id1,
            approved: false,
        })
        .unwrap();
    sup.poll_approval();
    assert!(sup.pending_approval.is_none());
    let deny_rep = sup
        .clients
        .get_mut(&cid)
        .unwrap()
        .out_buf
        .pop_front()
        .unwrap();
    assert_eq!(u16::from_be_bytes([deny_rep[2], deny_rep[3]]), 1);
    assert!(deny_rep[11..].starts_with(b"denied by host"));

    // 4. Timeout clears pending slot cleanly.
    sup.handle_install_req(cid, &req1);
    sup.pending_approval.as_mut().unwrap().deadline = Instant::now() - Duration::from_secs(1);
    sup.poll_approval();
    assert!(sup.pending_approval.is_none());
    let to_rep = sup
        .clients
        .get_mut(&cid)
        .unwrap()
        .out_buf
        .pop_front()
        .unwrap();
    assert_eq!(u16::from_be_bytes([to_rep[2], to_rep[3]]), 1);
    assert!(to_rep[11..].starts_with(b"install cancelled or timed out"));

    // 5. Approval enqueues PkgJob::Install (verified via pkg_in_flight == 1).
    sup.handle_install_req(cid, &req1);
    let id3 = sup.pending_approval.as_ref().unwrap().id;
    app_tx
        .send(ApprovalDecision {
            id: id3,
            approved: true,
        })
        .unwrap();
    sup.poll_approval();
    assert!(sup.pending_approval.is_none());
    assert_eq!(sup.pkg_in_flight, 1);

    let _ = fs::remove_dir_all(&state_dir);
}

#[test]
fn gurl_and_inbox_actions_relay_through_mux_with_validation() {
    assert!(valid_http_url(b"https://example.org/test?x=1"));
    assert!(!valid_http_url(b"file:///etc/passwd"));
    assert!(!valid_http_url(b"https://evil\n.com"));
    assert!(valid_inbox_put(&[
        0u8, 0, 0, 0, 0, 0, 0, 0, 4, 3, b'a', b'.', b'c', b'x', b'y', b'z', b'w'
    ]));
    assert!(!valid_inbox_put(&[
        0u8, 0, 0, 0, 0, 0, 0, 0, 1, 2, b'.', b'.', b'x'
    ]));

    let state_dir = std::env::temp_dir().join(format!("uc-rfb-act-{}", std::process::id()));
    let _ = fs::remove_dir_all(&state_dir);
    fs::create_dir_all(&state_dir).unwrap();
    let ln = UnixListener::bind(state_dir.join("uc3")).unwrap();
    let (mux_a, _mux_b) = UnixStream::pair().unwrap();
    let mut apps = BTreeMap::new();
    apps.insert("firefox".into(), ManifestEntry { flatpak_id: None });
    let mut sup = MuxSupervisor::new(
        ln,
        mux_a,
        state_dir.join("uc.pkg"),
        SupervisorConfig {
            state_dir: state_dir.clone(),
            auto_approve_install: true,
            approval_channel: false,
            manifest: GuestManifest { apps },
        },
    )
    .unwrap();
    let _cli = UnixStream::connect(state_dir.join("uc3")).unwrap();
    let _ = sup.step(10);
    let cid = *sup.clients.keys().next().unwrap();

    let op = make_open_payload("firefox", 640, 480);
    sup.clients
        .get_mut(&cid)
        .unwrap()
        .in_buf
        .extend_from_slice(&pack_host_msg(UC3H_OPEN, 0, &op));
    sup.process_client_msgs(cid);
    sup.mux_out.clear();

    sup.clients
        .get_mut(&cid)
        .unwrap()
        .in_buf
        .extend_from_slice(&pack_host_msg(UC3H_OPEN_URL, 0, b"https://example.org/"));
    sup.process_client_msgs(cid);
    let raw_url_frame = sup.mux_out.pop_front().unwrap();
    let url_frame = peek_mux_frame(&raw_url_frame).unwrap().unwrap();
    assert_eq!(url_frame.flags, UC3_MUX_ACTION);
    assert_eq!(url_frame.payload[0], UC3_ACTION_OPEN_URL);
    assert_eq!(&url_frame.payload[1..], b"https://example.org/");

    let mut ib = vec![1u8, 0, 0, 0, 0, 0, 0, 0, 4, 5];
    ib.extend_from_slice(b"a.pdf1234");
    sup.clients
        .get_mut(&cid)
        .unwrap()
        .in_buf
        .extend_from_slice(&pack_host_msg(UC3H_INBOX_PUT, 1, &ib));
    sup.process_client_msgs(cid);
    let raw_ib_frame = sup.mux_out.pop_front().unwrap();
    let ib_frame = peek_mux_frame(&raw_ib_frame).unwrap().unwrap();
    assert_eq!(ib_frame.flags, UC3_MUX_ACTION);
    assert_eq!(ib_frame.payload[0], UC3_ACTION_INBOX_PUT);
    assert_eq!(&ib_frame.payload[1..], ib.as_slice());

    let _ = fs::remove_dir_all(&state_dir);
}

#[test]
fn adopt_client_and_has_activity_distinguish_idle_control_clients() {
    let state_dir = std::env::temp_dir().join(format!("uc-rfb-adopt-{}", std::process::id()));
    let _ = fs::remove_dir_all(&state_dir);
    fs::create_dir_all(&state_dir).unwrap();
    let (_uc3_path, ln) = bind_uc3_listener(&state_dir).unwrap();
    let (mux_a, _mux_b) = UnixStream::pair().unwrap();
    let (cli_a, _cli_b) = UnixStream::pair().unwrap();

    let mut apps = BTreeMap::new();
    apps.insert("firefox".into(), ManifestEntry { flatpak_id: None });

    let mut sup = MuxSupervisor::new(
        ln,
        mux_a,
        state_dir.join("pkg.sock"),
        SupervisorConfig {
            state_dir: state_dir.clone(),
            auto_approve_install: false,
            approval_channel: false,
            manifest: GuestManifest { apps },
        },
    )
    .unwrap();
    assert!(!sup.has_activity());

    // 1. An adopted/connected idle control-only client must NOT block idle timeout.
    sup.adopt_client(cli_a);
    assert_eq!(sup.clients.len(), 1);
    assert!(
        !sup.has_activity(),
        "idle control-only socket must not keep VM active"
    );

    // 2. While a control RPC (pkgd list) is in flight or its reply is buffered, activity is true;
    // once drained, the open control socket returns to idle (false).
    let cid = *sup.clients.keys().next().unwrap();
    sup.pkg_in_flight = 1;
    assert!(sup.has_activity());
    sup.pkg_in_flight = 0;
    sup.apply_pkg_result(PkgResult::List {
        cid: Some(cid),
        installed: Ok(Vec::new()),
    });
    assert!(
        sup.has_activity(),
        "buffered UC3H_LIST_REPLY must keep supervisor active until flushed"
    );
    sup.clients.get_mut(&cid).unwrap().out_buf.clear();
    sup.clients.get_mut(&cid).unwrap().out_bytes = 0;
    sup.total_out_bytes = 0;
    assert!(
        !sup.has_activity(),
        "drained control socket must allow idle timeout even if peer stays connected"
    );

    // 3. Active print worker job counts as activity.
    let print_flag = Arc::new(AtomicBool::new(false));
    sup.set_print_activity(Arc::clone(&print_flag));
    assert!(!sup.has_activity());
    print_flag.store(true, Ordering::SeqCst);
    assert!(sup.has_activity());
    print_flag.store(false, Ordering::SeqCst);
    assert!(!sup.has_activity());

    // 4. Graphical RfbSession keeps has_activity() true even when mux_out is drained.
    let op = make_open_payload("firefox", 640, 480);
    sup.clients
        .get_mut(&cid)
        .unwrap()
        .in_buf
        .extend_from_slice(&pack_host_msg(UC3H_OPEN, 0, &op));
    sup.process_client_msgs(cid);
    sup.mux_out.clear();
    assert!(
        sup.has_activity(),
        "active graphical RfbSession must keep supervisor active"
    );

    let (_tx, rx) = mpsc::channel();
    sup.set_approval_rx(rx);
    assert!(sup.take_approval_rx().is_some());
    let _ = fs::remove_dir_all(&state_dir);
}

#[test]
fn post_restart_and_lazy_flatpak_reopen_syncs_manifest_from_pkgd() {
    let state_dir = std::env::temp_dir().join(format!("uc-rfb-sync-{}", std::process::id()));
    let _ = fs::remove_dir_all(&state_dir);
    fs::create_dir_all(&state_dir).unwrap();
    let (_uc3_path, ln) = bind_uc3_listener(&state_dir).unwrap();
    let (mux_a, _mux_b) = UnixStream::pair().unwrap();

    // Fake uc-pkgd Unix socket server simulating a VM that already has
    // org.gnome.Calculator installed in /etc/unclassic/manifest.json after restart/--lazy recycle.
    let pkg_sock = state_dir.join("uc.pkg");
    let pkg_ln = UnixListener::bind(&pkg_sock).unwrap();
    let pkg_srv = std::thread::spawn(move || {
        if let Ok((stream, _)) = pkg_ln.accept() {
            let mut reader = BufReader::new(stream.try_clone().unwrap());
            let mut line = String::new();
            let _ = reader.read_line(&mut line);
            let mut out = stream;
            let resp = serde_json::json!({
                "id": "rs-1",
                "op": "list-installed",
                "ok": true,
                "apps": [{
                    "flatpak_id": "org.gnome.Calculator",
                    "name": "Calculator",
                    "app_id": "org.gnome.calculator",
                    "in_manifest": true
                }]
            });
            let _ = writeln!(out, "{resp}");
        }
    });

    // Supervisor starts with stale default_manifest() + a stale uninstalled Flatpak entry.
    let mut apps = BTreeMap::new();
    apps.insert("firefox".into(), ManifestEntry { flatpak_id: None });
    apps.insert("geany".into(), ManifestEntry { flatpak_id: None });
    apps.insert(
        "org.stale.removed".into(),
        ManifestEntry {
            flatpak_id: Some("org.stale.Removed".into()),
        },
    );

    let mut sup = MuxSupervisor::new(
        ln,
        mux_a,
        pkg_sock,
        SupervisorConfig {
            state_dir: state_dir.clone(),
            auto_approve_install: false,
            approval_channel: false,
            manifest: GuestManifest { apps },
        },
    )
    .unwrap();

    // Client connects and immediately sends UC3H_OPEN(org.gnome.calculator) + pipelined UC3H_FOCUS(1)
    // WITHOUT calling UC3H_LIST first (simulating post-restart or --lazy reopen of a Flatpak).
    let (cli_a, _cli_b) = UnixStream::pair().unwrap();
    sup.adopt_client(cli_a);
    let cid = *sup.clients.keys().next().unwrap();
    let op = make_open_payload("org.gnome.calculator", 640, 480);
    {
        let c = sup.clients.get_mut(&cid).unwrap();
        c.in_buf.extend_from_slice(&pack_host_msg(UC3H_OPEN, 0, &op));
        c.in_buf
            .extend_from_slice(&pack_host_msg(UC3H_FOCUS, 0, &[1]));
    }
    sup.process_client_msgs(cid);

    // Must be queued awaiting pkgd sync rather than rejected.
    assert!(sup.clients.contains_key(&cid));
    assert!(sup.clients[&cid].pending_open);
    assert!(sup.has_activity());
    assert!(sup.bg_sync_in_flight);

    // Pump supervisor steps until uc-pkgd list-installed sync returns and completes the open.
    let deadline = Instant::now() + Duration::from_secs(3);
    while Instant::now() < deadline && !sup.manifest_synced {
        sup.step(20).unwrap();
    }
    pkg_srv.join().unwrap();

    assert!(sup.manifest_synced);
    assert!(!sup.bg_sync_in_flight);
    assert!(sup.cfg.manifest.apps.contains_key("firefox"));
    assert!(sup.cfg.manifest.apps.contains_key("geany"));
    assert_eq!(
        sup.cfg
            .manifest
            .apps
            .get("org.gnome.calculator")
            .and_then(|e| e.flatpak_id.as_deref()),
        Some("org.gnome.Calculator")
    );
    assert!(
        !sup.cfg.manifest.apps.contains_key("org.stale.removed"),
        "stale uninstalled Flatpak entry must be purged on sync"
    );

    // Client session must now be open and have queued UC3_MUX_OPEN for org.gnome.calculator.
    assert!(sup.clients[&cid].rfb.is_some());
    assert!(!sup.clients[&cid].pending_open);
    let raw_open = sup
        .mux_out
        .pop_front()
        .expect("UC3_MUX_OPEN must be queued after sync");
    let mux_f = peek_mux_frame(&raw_open).unwrap().unwrap();
    assert_eq!(mux_f.flags, UC3_MUX_OPEN);
    assert_eq!(mux_f.payload, b"org.gnome.calculator\x00640x480");

    // Once manifest_synced is true, opening an unknown/removed app rejects immediately.
    let (cli2_a, _cli2_b) = UnixStream::pair().unwrap();
    sup.adopt_client(cli2_a);
    let cid2 = *sup.clients.keys().last().unwrap();
    let bad_op = make_open_payload("org.stale.removed", 640, 480);
    sup.clients
        .get_mut(&cid2)
        .unwrap()
        .in_buf
        .extend_from_slice(&pack_host_msg(UC3H_OPEN, 0, &bad_op));
    sup.process_client_msgs(cid2);
    assert!(!sup.clients.contains_key(&cid2));

    let _ = fs::remove_dir_all(&state_dir);
}

#[test]
fn drain_rfb_queues_prevents_credit_deadlock_on_overflow_and_coalesces() {
    let state_dir = std::env::temp_dir().join(format!("uc-rfb-credit-{}", std::process::id()));
    let _ = fs::remove_dir_all(&state_dir);
    fs::create_dir_all(&state_dir).unwrap();
    let (_uc3_path, ln) = bind_uc3_listener(&state_dir).unwrap();
    let (mux_a, _mux_b) = UnixStream::pair().unwrap();
    let (cli_a, _cli_b) = UnixStream::pair().unwrap();

    let mut sup = MuxSupervisor::new(
        ln,
        mux_a,
        state_dir.join("pkg.sock"),
        SupervisorConfig {
            state_dir: state_dir.clone(),
            auto_approve_install: false,
            approval_channel: false,
            manifest: GuestManifest {
                apps: BTreeMap::new(),
            },
        },
    )
    .unwrap();
    sup.adopt_client(cli_a);
    let cid = *sup.clients.keys().next().unwrap();

    let sess = running_test_session(64, 64);
    {
        let c = sup.clients.get_mut(&cid).unwrap();
        c.channel_id = Some(sess.channel_id);
        c.epoch = sess.epoch;
        c.rfb = Some(sess);
    }

    // 1. Overflow case: total_out_bytes is saturated by other clients so UC3H_FRAME cannot fit.
    sup.total_out_bytes = MAX_TOTAL_OUT_BYTES - 8;
    let frame1 = make_raw_full_fbu(64, 64, |_, _| [10, 20, 30, 0]);
    let mut agg = 0usize;
    sup.clients
        .get_mut(&cid)
        .unwrap()
        .rfb
        .as_mut()
        .unwrap()
        .feed_rfb_bytes(&frame1, &mut agg)
        .unwrap();
    assert_eq!(
        sup.clients[&cid].rfb.as_ref().unwrap().pending_credit_rev,
        Some(1)
    );
    sup.drain_rfb_queues(cid);

    // Credit must be released and full refresh scheduled (never deadlocked!).
    {
        let rfb = sup.clients[&cid].rfb.as_ref().unwrap();
        assert_eq!(
            rfb.pending_credit_rev, None,
            "dropped UC3H_FRAME must never leave pending_credit_rev armed"
        );
        assert!(rfb.dirty_full);
        assert!(rfb.need_full_frame);
        assert!(rfb.frame_backpressure_retry);
    }
    assert!(sup.clients[&cid].out_buf.is_empty());

    // Once queue pressure clears, pump_backpressure_retries emits a fresh full frame cleanly.
    sup.total_out_bytes = 0;
    sup.pump_backpressure_retries();
    let recovered = sup
        .clients
        .get_mut(&cid)
        .unwrap()
        .out_buf
        .pop_front()
        .expect("fresh UC3H_FRAME must be emitted after queue space frees");
    assert_eq!(u16::from_be_bytes([recovered[0], recovered[1]]), UC3H_FRAME);
    let rec_rev = u32::from_be_bytes([recovered[8], recovered[9], recovered[10], recovered[11]]);
    let rec_flags = u16::from_be_bytes([recovered[16], recovered[17]]);
    assert_ne!(rec_flags & UC3H_FRAME_FULL, 0);
    assert_eq!(
        sup.clients[&cid].rfb.as_ref().unwrap().pending_credit_rev,
        Some(rec_rev)
    );

    // 2. Coalesce case: an older unsent UC3H_FRAME occupies nearly all of MAX_CLIENT_OUT_BYTES;
    // a new UC3H_FRAME replaces it cleanly instead of overflowing.
    {
        let c = sup.clients.get_mut(&cid).unwrap();
        c.out_buf.clear();
        c.out_bytes = 0;
        sup.total_out_bytes = 0;
        let big_old_payload = vec![0u8; MAX_CLIENT_OUT_BYTES - 128];
        let old_frame = pack_host_msg(UC3H_FRAME, 0, &big_old_payload);
        sup.total_out_bytes = old_frame.len();
        c.queue_msg(old_frame);
        // Simulate new frame ready to emit.
        let rfb = c.rfb.as_mut().unwrap();
        rfb.pending_credit_rev = None;
        rfb.dirty_full = true;
        rfb.maybe_emit_frame();
    }
    sup.drain_rfb_queues(cid);
    assert_eq!(sup.clients[&cid].out_buf.len(), 1);
    let newest = &sup.clients[&cid].out_buf[0];
    assert_eq!(u16::from_be_bytes([newest[0], newest[1]]), UC3H_FRAME);
    let newest_rev = u32::from_be_bytes([newest[8], newest[9], newest[10], newest[11]]);
    assert_eq!(
        sup.clients[&cid].rfb.as_ref().unwrap().pending_credit_rev,
        Some(newest_rev)
    );

    let _ = fs::remove_dir_all(&state_dir);
}

#[test]
fn caps_classification_distinguishes_browsers_utilities_and_document_apps() {
    assert_eq!(classify_app_caps("firefox", ""), UC_PROF_CAP_BROWSER);
    assert_eq!(
        classify_app_caps("org.mozilla.firefox", "org.mozilla.firefox"),
        UC_PROF_CAP_BROWSER
    );
    assert_eq!(classify_app_caps("galculator", ""), UC_PROF_CAP_NONE);
    assert_eq!(
        classify_app_caps("org.gnome.calculator", "org.gnome.Calculator"),
        UC_PROF_CAP_NONE
    );
    assert_eq!(classify_app_caps("geany", ""), UC_PROF_CAP_DOCUMENT);
    assert_eq!(
        classify_app_caps("org.gnome.texteditor", "org.gnome.TextEditor"),
        UC_PROF_CAP_DOCUMENT
    );
    assert_eq!(
        classify_app_caps("org.libreoffice.libreoffice", "org.libreoffice.LibreOffice"),
        UC_PROF_CAP_DOCUMENT
    );

    // Verify UC3H_LIST_REPLY wire entries carry classified caps (not hardcoded 2).
    let state_dir = std::env::temp_dir().join(format!("uc-rfb-caps-{}", std::process::id()));
    let _ = fs::remove_dir_all(&state_dir);
    fs::create_dir_all(&state_dir).unwrap();
    let (_uc3_path, ln) = bind_uc3_listener(&state_dir).unwrap();
    let (mux_a, _mux_b) = UnixStream::pair().unwrap();
    let (cli_a, _cli_b) = UnixStream::pair().unwrap();

    let mut apps = BTreeMap::new();
    apps.insert("firefox".into(), ManifestEntry { flatpak_id: None });
    apps.insert("geany".into(), ManifestEntry { flatpak_id: None });

    let mut sup = MuxSupervisor::new(
        ln,
        mux_a,
        state_dir.join("pkg.sock"),
        SupervisorConfig {
            state_dir: state_dir.clone(),
            auto_approve_install: false,
            approval_channel: false,
            manifest: GuestManifest { apps },
        },
    )
    .unwrap();
    sup.adopt_client(cli_a);
    let cid = *sup.clients.keys().next().unwrap();

    sup.apply_pkg_result(PkgResult::List {
        cid: Some(cid),
        installed: Ok(vec![InstalledFlatpak {
            flatpak_id: "org.gnome.Calculator".into(),
            name: "Calculator".into(),
            app_id: "org.gnome.calculator".into(),
            in_manifest: true,
            icon_png_base64: String::new(),
        }]),
    });

    let pkt = sup
        .clients
        .get_mut(&cid)
        .unwrap()
        .out_buf
        .pop_front()
        .unwrap();
    assert_eq!(u16::from_be_bytes([pkt[0], pkt[1]]), UC3H_LIST_REPLY);
    let payload = &pkt[8..];
    let count = u16::from_be_bytes([payload[0], payload[1]]) as usize;
    let mut off = 2usize;
    let mut caps_by_app = BTreeMap::new();
    for _ in 0..count {
        let app_len = payload[off] as usize;
        let fp_len = payload[off + 1] as usize;
        let title_len = payload[off + 2] as usize;
        let caps = payload[off + 3];
        let app_start = off + 9;
        let app_id = std::str::from_utf8(&payload[app_start..app_start + app_len])
            .unwrap()
            .to_string();
        caps_by_app.insert(app_id, caps);
        off = app_start + app_len + fp_len + title_len + 1600;
    }
    assert_eq!(caps_by_app.get("firefox"), Some(&UC_PROF_CAP_BROWSER));
    assert_eq!(caps_by_app.get("geany"), Some(&UC_PROF_CAP_DOCUMENT));
    assert_eq!(
        caps_by_app.get("org.gnome.calculator"),
        Some(&UC_PROF_CAP_NONE)
    );
    assert_eq!(
        caps_by_app.get("org.gnome.texteditor"),
        Some(&UC_PROF_CAP_DOCUMENT)
    );

    let _ = fs::remove_dir_all(&state_dir);
}

#[test]
fn pipelined_prefetch_and_shm_framebuffer_emit_and_clean_up() {
    let shm_dir = std::env::temp_dir().join(format!("uc-rfb-shm-{}", std::process::id()));
    let _ = fs::remove_dir_all(&shm_dir);
    fs::create_dir_all(&shm_dir).unwrap();
    let open = OpenReq {
        width: 64,
        height: 64,
        depth: 32,
        app_id: "geany".into(),
    };
    let mut agg = 0usize;
    let shm_file_path: PathBuf;
    {
        let mut sess = RfbSession::new(2, 7, open);
        sess.set_shm_dir(Some(shm_dir.clone()));
        sess.feed_rfb_bytes(b"RFB 003.008\n", &mut agg).unwrap();
        sess.out_mux.clear();
        sess.feed_rfb_bytes(&[1, 1], &mut agg).unwrap();
        sess.out_mux.clear();
        sess.feed_rfb_bytes(&[0, 0, 0, 0], &mut agg).unwrap();
        sess.out_mux.clear();
        let mut srv_init = vec![0u8; 24];
        srv_init[0..2].copy_from_slice(&64u16.to_be_bytes());
        srv_init[2..4].copy_from_slice(&64u16.to_be_bytes());
        sess.feed_rfb_bytes(&srv_init, &mut agg).unwrap();
        assert_eq!(sess.out_mux.len(), 2); // init cmds + initial full FBU request
        sess.out_mux.clear();

        let make_fbu = |b: u8, g: u8, r: u8| {
            let mut fbu = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
            fbu.extend_from_slice(&0u16.to_be_bytes());
            fbu.extend_from_slice(&0u16.to_be_bytes());
            fbu.extend_from_slice(&1u16.to_be_bytes());
            fbu.extend_from_slice(&1u16.to_be_bytes());
            fbu.extend_from_slice(&RFB_ENC_RAW.to_be_bytes());
            fbu.extend_from_slice(&[b, g, r, 0]);
            fbu
        };

        // Frame 1 arrives -> emitted via SHM AND immediately prefetches frame 2 while credit pending!
        sess.feed_rfb_bytes(&make_fbu(10, 20, 30), &mut agg)
            .unwrap();
        assert_eq!(sess.out_mux.len(), 1); // pipelined FBU request sent right away!
        sess.out_mux.clear();
        let msg1 = sess.out_uc3.pop_front().unwrap();
        let flags1 = u16::from_be_bytes([msg1[16], msg1[17]]);
        assert_ne!(flags1 & UC3H_FRAME_SHM, 0);
        let nlen = msg1[20] as usize;
        let name = std::str::from_utf8(&msg1[21..21 + nlen]).unwrap();
        assert!(name.starts_with("ucfb-"));
        shm_file_path = shm_dir.join(name);
        let shm_bytes = fs::read(&shm_file_path).unwrap();
        assert_eq!(shm_bytes.len(), 64 * 64 * 4);
        assert_eq!(&shm_bytes[0..4], &[0xFF, 30, 20, 10]);

        // Prefetched frame 2 completes before PRESENT -> held cleanly, zero RFB spam.
        sess.feed_rfb_bytes(&make_fbu(40, 50, 60), &mut agg)
            .unwrap();
        assert!(sess.out_uc3.is_empty());
        assert!(sess.out_mux.is_empty());

        // PRESENT(rev=1) -> emits frame 2 immediately AND requests frame 3.
        sess.handle_uc3(HostMsg {
            msg_type: UC3H_PRESENT,
            flags: 0,
            payload: 1u32.to_be_bytes().to_vec(),
        })
        .unwrap();
        assert_eq!(sess.out_mux.len(), 1);
        let msg2 = sess.out_uc3.pop_front().unwrap();
        assert_eq!(
            u32::from_be_bytes([msg2[8], msg2[9], msg2[10], msg2[11]]),
            2
        );
        let shm_bytes2 = fs::read(&shm_file_path).unwrap();
        assert_eq!(&shm_bytes2[0..4], &[0xFF, 60, 50, 40]);
    }
    assert!(!shm_file_path.exists());
    let _ = fs::remove_dir_all(&shm_dir);
}

fn running_test_session(w: u16, h: u16) -> RfbSession {
    let mut agg = 0usize;
    let open = OpenReq {
        width: w,
        height: h,
        depth: 32,
        app_id: "firefox".into(),
    };
    let mut sess = RfbSession::new(3, 1, open);
    sess.feed_rfb_bytes(b"RFB 003.008\n", &mut agg).unwrap();
    sess.feed_rfb_bytes(&[1, 1], &mut agg).unwrap();
    sess.feed_rfb_bytes(&[0, 0, 0, 0], &mut agg).unwrap();
    let mut srv_init = vec![0u8; 24];
    srv_init[0..2].copy_from_slice(&w.to_be_bytes());
    srv_init[2..4].copy_from_slice(&h.to_be_bytes());
    sess.feed_rfb_bytes(&srv_init, &mut agg).unwrap();
    sess.out_mux.clear();
    sess
}

fn make_raw_full_fbu(w: u16, h: u16, fill_fn: impl Fn(u16, u16) -> [u8; 4]) -> Vec<u8> {
    let mut fbu = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&w.to_be_bytes());
    fbu.extend_from_slice(&h.to_be_bytes());
    fbu.extend_from_slice(&RFB_ENC_RAW.to_be_bytes());
    for row in 0..h {
        for col in 0..w {
            fbu.extend_from_slice(&fill_fn(col, row));
        }
    }
    fbu
}

#[test]
fn identical_raw_frame_triggers_idle_backoff_and_emits_nothing() {
    let mut sess = running_test_session(64, 64);
    let mut agg = 0usize;
    let frame_a = make_raw_full_fbu(64, 64, |_, _| [1, 2, 3, 0]);
    sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
    assert_eq!(sess.out_uc3.len(), 1);
    sess.out_uc3.clear();
    sess.out_mux.clear();

    // Acknowledge frame 1 so credit is free (prefetch FBU #2 is already in flight).
    sess.handle_uc3(HostMsg {
        msg_type: UC3H_PRESENT,
        flags: 0,
        payload: 1u32.to_be_bytes().to_vec(),
    })
    .unwrap();
    assert!(sess.rfb_update_in_flight);
    sess.out_mux.clear();

    sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
    assert!(
        sess.out_uc3.is_empty(),
        "identical frame must not emit UC3H_FRAME"
    );
    assert!(
        sess.next_update_at.is_some(),
        "identical frame must schedule idle backoff"
    );
    assert_eq!(sess.idle_streak, 1);
    assert!(
        sess.out_mux.is_empty(),
        "must wait for backoff before next FBU request"
    );
}

#[test]
fn partial_row_change_inside_full_raw_fbu_emits_tight_dirty_rect() {
    let mut sess = running_test_session(64, 64);
    let mut agg = 0usize;
    let frame_a = make_raw_full_fbu(64, 64, |_, _| [10, 20, 30, 0]);
    sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
    sess.out_uc3.clear();
    sess.handle_uc3(HostMsg {
        msg_type: UC3H_PRESENT,
        flags: 0,
        payload: 1u32.to_be_bytes().to_vec(),
    })
    .unwrap();
    sess.out_mux.clear();

    let frame_b = make_raw_full_fbu(64, 64, |_, y| {
        if (2..=4).contains(&y) {
            [99, 88, 77, 0]
        } else {
            [10, 20, 30, 0]
        }
    });
    sess.feed_rfb_bytes(&frame_b, &mut agg).unwrap();
    let msg = sess
        .out_uc3
        .pop_front()
        .expect("changed rows must emit frame");
    let nrects = u16::from_be_bytes([msg[18], msg[19]]);
    assert_eq!(nrects, 1);
    let rx = u16::from_be_bytes([msg[20], msg[21]]);
    let ry = u16::from_be_bytes([msg[22], msg[23]]);
    let rw = u16::from_be_bytes([msg[24], msg[25]]);
    let rh = u16::from_be_bytes([msg[26], msg[27]]);
    assert_eq!((rx, ry, rw, rh), (0, 2, 64, 3));
    assert_eq!(sess.idle_streak, 0);
    assert!(sess.next_update_at.is_none());
}

#[test]
fn input_clears_idle_backoff_and_requests_update_immediately() {
    let mut sess = running_test_session(64, 64);
    let mut agg = 0usize;
    let frame_a = make_raw_full_fbu(64, 64, |_, _| [1, 2, 3, 0]);
    sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
    sess.out_uc3.clear();
    sess.handle_uc3(HostMsg {
        msg_type: UC3H_PRESENT,
        flags: 0,
        payload: 1u32.to_be_bytes().to_vec(),
    })
    .unwrap();
    sess.out_mux.clear();

    sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
    assert!(sess.next_update_at.is_some());
    assert!(sess.out_mux.is_empty());

    sess.handle_uc3(HostMsg {
        msg_type: UC3H_FOCUS,
        flags: 0,
        payload: vec![1],
    })
    .unwrap();
    assert_eq!(sess.idle_streak, 0);
    assert!(sess.next_update_at.is_none());
    assert_eq!(sess.out_mux.len(), 1);
    sess.out_mux.clear();

    // Trigger idle backoff again, then wake via UC3H_INPUT pointer move.
    sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
    assert!(sess.next_update_at.is_some());
    let mut ptr = [0u8; 8];
    ptr[0] = UC3_INPUT_POINTER_MOVE;
    ptr[2..4].copy_from_slice(&3u16.to_be_bytes());
    ptr[4..6].copy_from_slice(&4u16.to_be_bytes());
    sess.handle_uc3(HostMsg {
        msg_type: UC3H_INPUT,
        flags: 0,
        payload: ptr.to_vec(),
    })
    .unwrap();
    assert_eq!(sess.idle_streak, 0);
    assert!(sess.next_update_at.is_none());
    assert_eq!(sess.out_mux.len(), 2); // pointer event + immediate FBU request
}

#[test]
fn latest_frame_wins_allows_overwrite_after_33ms_while_credit_pending() {
    let mut sess = running_test_session(64, 64);
    let mut agg = 0usize;
    let frame_1 = make_raw_full_fbu(64, 64, |_, _| [1, 1, 1, 0]);
    sess.feed_rfb_bytes(&frame_1, &mut agg).unwrap();
    assert_eq!(sess.pending_credit_rev, Some(1));
    sess.out_uc3.clear();
    sess.out_mux.clear();

    // First prefetch completes before PRESENT: throttled while < 33ms.
    let frame_2 = make_raw_full_fbu(64, 64, |_, _| [2, 2, 2, 0]);
    sess.feed_rfb_bytes(&frame_2, &mut agg).unwrap();
    assert!(sess.prefetched_while_pending);
    assert!(sess.out_mux.is_empty());
    assert!(sess.next_update_at.is_some());

    // Simulate 40ms elapsed while credit is still held -> timer wakes to overwrite stale prefetch.
    sess.last_pending_prefetch_at = Some(Instant::now() - Duration::from_millis(40));
    sess.next_update_at = Some(Instant::now() - Duration::from_millis(1));
    sess.maybe_request_update();
    assert_eq!(sess.out_mux.len(), 1);
    assert!(sess.rfb_update_in_flight);
}

#[test]
fn extended_desktop_size_same_geometry_keeps_incremental_mode() {
    let mut sess = running_test_session(64, 64);
    let mut agg = 0usize;
    // Simulate wayvnc echoing ExtendedDesktopSize(x=0, w=64, h=64) alongside Raw pixels
    // in response to our initial non-incremental FramebufferUpdateRequest.
    let mut fbu = vec![RFB_S2C_FB_UPDATE, 0, 0, 2];
    // Rect 1: ExtendedDesktopSize same geometry (64x64)
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&64u16.to_be_bytes());
    fbu.extend_from_slice(&64u16.to_be_bytes());
    fbu.extend_from_slice(&RFB_ENC_EXTENDED_DESKTOP_SIZE.to_be_bytes());
    fbu.extend_from_slice(&[1, 0, 0, 0]); // 1 screen
    fbu.extend_from_slice(&7u32.to_be_bytes());
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&64u16.to_be_bytes());
    fbu.extend_from_slice(&64u16.to_be_bytes());
    fbu.extend_from_slice(&0u32.to_be_bytes());
    // Rect 2: 64x64 Raw pixels
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&64u16.to_be_bytes());
    fbu.extend_from_slice(&64u16.to_be_bytes());
    fbu.extend_from_slice(&RFB_ENC_RAW.to_be_bytes());
    fbu.extend(std::iter::repeat_n([5, 6, 7, 0], 64 * 64).flatten());

    sess.feed_rfb_bytes(&fbu, &mut agg).unwrap();
    assert!(!sess.dirty_full);
    assert!(!sess.need_full_frame);
    let req = sess
        .out_mux
        .pop_front()
        .expect("next FBU request must be queued");
    assert_eq!(req[0], RFB_C2S_FB_UPDATE_REQ);
    assert_eq!(
        req[1], 1,
        "must request incremental updates, not non-incremental loop"
    );
}

#[test]
fn raw_padding_byte_noise_does_not_mark_dirty_or_emit_frame() {
    let mut sess = running_test_session(64, 64);
    let mut agg = 0usize;
    let frame_a = make_raw_full_fbu(64, 64, |x, y| [x as u8, y as u8, 42, 0x00]);
    sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
    sess.out_uc3.clear();
    sess.handle_uc3(HostMsg {
        msg_type: UC3H_PRESENT,
        flags: 0,
        payload: 1u32.to_be_bytes().to_vec(),
    })
    .unwrap();

    // Only X padding byte[3] differs -> must be treated as unchanged.
    let frame_b = make_raw_full_fbu(64, 64, |x, y| [x as u8, y as u8, 42, 0x7F]);
    sess.feed_rfb_bytes(&frame_b, &mut agg).unwrap();
    assert!(sess.out_uc3.is_empty());
    assert!(sess.dirty_rects.is_empty());
    assert_eq!(sess.idle_streak, 1);
}

#[test]
fn copyrect_and_16bpp_emit_expected_mac_be_pixels() {
    let mut sess = running_test_session(64, 64);
    sess.pixel_depth = 16;
    let mut agg = 0usize;

    // Top rows: bright red [B=0, G=0, R=255, X=13]; rows >= 4: black.
    let frame_a = make_raw_full_fbu(64, 64, |_x, y| {
        if y < 4 {
            [0x00, 0x00, 0xFF, 0x13]
        } else {
            [0x00, 0x00, 0x00, 0x00]
        }
    });
    sess.feed_rfb_bytes(&frame_a, &mut agg).unwrap();
    let msg16 = sess.out_uc3.pop_front().unwrap();
    let flags16 = u16::from_be_bytes([msg16[16], msg16[17]]);
    assert_ne!(flags16 & UC3H_FRAME_DEPTH16, 0);
    // Header (8) + rev/w/h/flags/rects (12) + rect hdr (8) -> red RGB555 BE = 0x7C00
    assert_eq!(&msg16[28..30], &[0x7C, 0x00]);
    sess.handle_uc3(HostMsg {
        msg_type: UC3H_PRESENT,
        flags: 0,
        payload: 1u32.to_be_bytes().to_vec(),
    })
    .unwrap();

    // CopyRect from (0,0) 8x4 to (8,10), switching depth to 32bpp.
    sess.pixel_depth = 32;
    let mut cp = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
    cp.extend_from_slice(&8u16.to_be_bytes());
    cp.extend_from_slice(&10u16.to_be_bytes());
    cp.extend_from_slice(&8u16.to_be_bytes());
    cp.extend_from_slice(&4u16.to_be_bytes());
    cp.extend_from_slice(&RFB_ENC_COPYRECT.to_be_bytes());
    cp.extend_from_slice(&0u16.to_be_bytes());
    cp.extend_from_slice(&0u16.to_be_bytes());
    sess.feed_rfb_bytes(&cp, &mut agg).unwrap();
    let msg32 = sess.out_uc3.pop_front().unwrap();
    let flags32 = u16::from_be_bytes([msg32[16], msg32[17]]);
    assert_eq!(flags32 & UC3H_FRAME_DEPTH16, 0);
    assert_eq!(&msg32[28..32], &[0xFF, 0xFF, 0x00, 0x00]);
}

#[test]
fn tight_fill_rect_emits_mac_be_argb32_and_skips_duplicate_frame() {
    let mut sess = running_test_session(64, 64);
    let mut agg = 0usize;
    let mut fbu = vec![RFB_S2C_FB_UPDATE, 0, 0, 1];
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&0u16.to_be_bytes());
    fbu.extend_from_slice(&64u16.to_be_bytes());
    fbu.extend_from_slice(&64u16.to_be_bytes());
    fbu.extend_from_slice(&RFB_ENC_TIGHT.to_be_bytes());
    // Fill subencoding (0x80) with LE TPIXEL [B=0x11, G=0x22, R=0x33]
    fbu.extend_from_slice(&[0x80, 0x11, 0x22, 0x33]);

    // Feed fragmented byte-by-byte across Tight rect boundary to verify probe_rect_len.
    for b in &fbu[..fbu.len() - 1] {
        sess.feed_rfb_bytes(&[*b], &mut agg).unwrap();
        assert!(sess.out_uc3.is_empty());
    }
    sess.feed_rfb_bytes(&fbu[fbu.len() - 1..], &mut agg)
        .unwrap();
    let msg = sess.out_uc3.pop_front().unwrap();
    assert_eq!(&msg[28..32], &[0xFF, 0x33, 0x22, 0x11]);
    assert_eq!(sess.tight.stats.fill_rects, 1);

    sess.handle_uc3(HostMsg {
        msg_type: UC3H_PRESENT,
        flags: 0,
        payload: 1u32.to_be_bytes().to_vec(),
    })
    .unwrap();
    sess.feed_rfb_bytes(&fbu, &mut agg).unwrap();
    assert!(sess.out_uc3.is_empty());
    assert_eq!(sess.idle_streak, 1);
}

#[test]
fn close_client_drops_immediately_when_out_buf_cap_prevents_flush_queueing() {
    let state_dir = std::env::temp_dir().join(format!("uc-rfb-close-cap-{}", std::process::id()));
    let _ = fs::remove_dir_all(&state_dir);
    fs::create_dir_all(&state_dir).unwrap();
    let (_uc3_path, ln) = bind_uc3_listener(&state_dir).unwrap();
    let (mux_a, _mux_b) = UnixStream::pair().unwrap();
    let (cli_a, _cli_b) = UnixStream::pair().unwrap();

    let mut sup = MuxSupervisor::new(
        ln,
        mux_a,
        state_dir.join("pkg.sock"),
        SupervisorConfig {
            state_dir: state_dir.clone(),
            auto_approve_install: false,
            approval_channel: false,
            manifest: GuestManifest {
                apps: BTreeMap::new(),
            },
        },
    )
    .unwrap();
    sup.adopt_client(cli_a);
    let cid = *sup.clients.keys().next().unwrap();
    sup.total_out_bytes = super::MAX_TOTAL_OUT_BYTES;
    sup.close_client_with_reason(cid, crate::protocol::UC3_CLOSE_ERROR);
    assert!(!sup.clients.contains_key(&cid));
    let _ = fs::remove_dir_all(&state_dir);
}

#[test]
fn catalog_icons_survive_install_and_are_distinct_at_both_sizes() {
    let ids = ["firefox", "geany"]
        .into_iter()
        .map(str::to_owned)
        .chain(CURATED_FLATHUB.iter().map(|(id, _)| id.to_ascii_lowercase()));
    let mut large = std::collections::HashSet::new();
    let mut small = std::collections::HashSet::new();
    for id in ids {
        let suite = crate::icons::catalog_suite(&id).expect("missing catalog artwork");
        assert_eq!(suite, fallback_classic_suite(&id));
        assert_eq!(suite, crate::pkgd::icon_suite_from_b64(&id, ""));
        for mask in [&suite.icn_sharp[128..], &suite.ics_sharp[32..]] {
            let opaque = mask.iter().map(|b| b.count_ones() as usize).sum::<usize>();
            assert!((mask.len() * 2..mask.len() * 8).contains(&opaque), "{id}");
        }
        assert!(large.insert(suite.icl8));
        assert!(small.insert(suite.ics8));
    }
    assert!(crate::icons::catalog_suite("org.example.unknown").is_none());
}
