//! uc-supervisor: standalone Rust host supervisor for Debian 13 + uc3 + RFB 003.008.

mod icons;
mod keys;
mod pixel;
mod pkgd;
mod print;
mod protocol;
mod rfb;
mod tight;
mod vm;

use crate::pkgd::{GuestManifest, ManifestEntry};
use crate::print::PrintWorker;
use crate::rfb::{bind_uc3_listener, ApprovalDecision, MuxSupervisor, SupervisorConfig};
use crate::vm::{GpuMode, RunningAppliance, VkIcd, VmBackend, VmConfig};
use std::collections::BTreeMap;
use std::io::{BufRead, Read, Write};
use std::os::unix::io::AsRawFd;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc;
use std::sync::Arc;
use std::time::{Duration, Instant};

struct Args {
    appliance: PathBuf,
    build: PathBuf,
    runtime_dir: PathBuf,
    audio: bool,
    online: bool,
    auto_approve_install: bool,
    approval_channel: bool,
    prints_dir: Option<PathBuf>,
    backend: VmBackend,
    gpu: GpuMode,
    vk_icd: VkIcd,
    gpu_shm_mb: u32,
    verify_live: bool,
    lazy: bool,
    idle_timeout_secs: u64,
}

fn parse_backend(s: &str) -> Result<VmBackend, String> {
    match s {
        "qemu" => Ok(VmBackend::Qemu),
        "krun" => Ok(VmBackend::Krun),
        other => Err(format!("unsupported --vm-backend {other}")),
    }
}

fn parse_gpu(s: &str) -> Result<GpuMode, String> {
    match s {
        "off" => Ok(GpuMode::Off),
        "venus" => Ok(GpuMode::Venus),
        other => Err(format!("unsupported --gpu {other}")),
    }
}

fn parse_vk_icd(s: &str) -> Result<VkIcd, String> {
    match s {
        "auto" => Ok(VkIcd::Auto),
        "kosmickrisp" => Ok(VkIcd::KosmicKrisp),
        "moltenvk" => Ok(VkIcd::MoltenVk),
        other => Err(format!("unsupported --vk-icd {other}")),
    }
}

fn parse_args() -> Result<Args, String> {
    parse_args_from(std::env::args().skip(1))
}

fn parse_args_from<I: IntoIterator<Item = String>>(args: I) -> Result<Args, String> {
    let mut appliance: Option<PathBuf> = None;
    let mut build: Option<PathBuf> = None;
    let mut runtime_dir: Option<PathBuf> = None;
    let mut audio = true;
    let mut online = true;
    let mut auto_approve_install = false;
    let mut approval_channel = false;
    let mut prints_dir: Option<PathBuf> = None;
    let mut backend = VmBackend::Qemu;
    let mut gpu = GpuMode::Off;
    let mut vk_icd = VkIcd::Auto;
    let mut gpu_shm_mb: u32 = 1024;
    let mut verify_live = false;
    let mut lazy = false;
    let mut idle_timeout_secs: u64 = 300;

    let mut it = args.into_iter();
    while let Some(flag) = it.next() {
        match flag.as_str() {
            "--appliance" => appliance = Some(PathBuf::from(it.next().ok_or("missing --appliance")?)),
            "--build" => build = Some(PathBuf::from(it.next().ok_or("missing --build")?)),
            "--runtime-dir" => {
                runtime_dir = Some(PathBuf::from(it.next().ok_or("missing --runtime-dir")?))
            }
            "--audio" => audio = true,
            "--no-audio" => audio = false,
            "--offline" => online = false,
            "--auto-approve-install" => auto_approve_install = true,
            "--approval-channel=stdio" => approval_channel = true,
            "--approval-channel" => {
                let mode = it.next().ok_or("missing --approval-channel")?;
                if mode != "stdio" {
                    return Err(format!("unsupported --approval-channel {mode}"));
                }
                approval_channel = true;
            }
            "--prints-dir" => prints_dir = Some(PathBuf::from(it.next().ok_or("missing --prints-dir")?)),
            "--vm-backend" => backend = parse_backend(&it.next().ok_or("missing --vm-backend")?)?,
            "--vm-backend=qemu" => backend = VmBackend::Qemu,
            "--vm-backend=krun" => backend = VmBackend::Krun,
            "--gpu" => gpu = parse_gpu(&it.next().ok_or("missing --gpu")?)?,
            "--gpu=off" => gpu = GpuMode::Off,
            "--gpu=venus" => gpu = GpuMode::Venus,
            "--vk-icd" => vk_icd = parse_vk_icd(&it.next().ok_or("missing --vk-icd")?)?,
            "--vk-icd=auto" => vk_icd = VkIcd::Auto,
            "--vk-icd=kosmickrisp" => vk_icd = VkIcd::KosmicKrisp,
            "--vk-icd=moltenvk" => vk_icd = VkIcd::MoltenVk,
            "--gpu-shm-mb" => {
                let raw = it.next().ok_or("missing --gpu-shm-mb")?;
                gpu_shm_mb = raw.parse::<u32>().map_err(|_| format!("invalid --gpu-shm-mb {raw}"))?;
            }
            "--verify-live" => verify_live = true,
            "--lazy" => lazy = true,
            "--idle-timeout" => {
                let raw = it.next().ok_or("missing --idle-timeout")?;
                idle_timeout_secs = raw
                    .parse::<u64>()
                    .map_err(|_| format!("invalid --idle-timeout {raw}"))?;
            }
            other if other.starts_with("--idle-timeout=") => {
                let raw = &other["--idle-timeout=".len()..];
                idle_timeout_secs = raw
                    .parse::<u64>()
                    .map_err(|_| format!("invalid --idle-timeout {raw}"))?;
            }
            other => return Err(format!("unknown flag {other}")),
        }
    }
    if gpu == GpuMode::Venus && backend != VmBackend::Krun {
        return Err("--gpu=venus requires --vm-backend=krun".into());
    }
    if lazy && verify_live {
        return Err("--lazy cannot be combined with --verify-live".into());
    }
    Ok(Args {
        appliance: appliance.ok_or("--appliance is required")?,
        build: build.ok_or("--build is required")?,
        runtime_dir: runtime_dir.ok_or("--runtime-dir is required")?,
        audio,
        online,
        auto_approve_install,
        approval_channel,
        prints_dir,
        backend,
        gpu,
        vk_icd,
        gpu_shm_mb,
        verify_live,
        lazy,
        idle_timeout_secs,
    })
}

fn default_manifest() -> GuestManifest {
    let mut apps = BTreeMap::new();
    for id in ["firefox", "geany"] {
        apps.insert(id.to_string(), ManifestEntry { flatpak_id: None });
    }
    GuestManifest { apps }
}

static STOP_FLAG: AtomicBool = AtomicBool::new(false);

extern "C" fn on_signal(_sig: libc::c_int) {
    STOP_FLAG.store(true, Ordering::SeqCst);
}

fn run_live_self_verify(rt_dir: &Path, sup: &mut MuxSupervisor) -> Result<(), String> {
    use crate::protocol::{
        pack_host_msg, pop_reply_msg, UC3H_CLOSE, UC3H_CLOSED, UC3H_FRAME, UC3H_INSTALL_REPLY,
        UC3H_INSTALL_REQ, UC3H_LIST, UC3H_LIST_REPLY, UC3H_OPEN, UC3H_PAUSE, UC3H_PRESENT,
        UC3H_RESIZE, UC3H_RESIZED,
    };
    use std::io::Write;
    use std::os::unix::net::UnixStream;

    let uc3_path = rt_dir.join("uc3");
    let step_until = |sup: &mut MuxSupervisor,
                      cli: &mut UnixStream,
                      buf: &mut Vec<u8>,
                      pred: &dyn Fn(&crate::protocol::HostMsg) -> bool,
                      wait: Duration|
     -> Result<crate::protocol::HostMsg, String> {
        let deadline = Instant::now() + wait;
        let _ = cli.set_nonblocking(true);
        let mut tmp = [0u8; 65536];
        while Instant::now() < deadline {
            sup.step(20)?;
            let mut got_eof = false;
            loop {
                match cli.read(&mut tmp) {
                    Ok(0) => {
                        got_eof = true;
                        break;
                    }
                    Ok(n) => buf.extend_from_slice(&tmp[..n]),
                    Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => break,
                    Err(e) => return Err(format!("read uc3: {e}")),
                }
            }
            while let Some(msg) = pop_reply_msg(buf).map_err(|e| e.to_string())? {
                if pred(&msg) {
                    return Ok(msg);
                }
            }
            if got_eof {
                return Err("uc3 closed unexpectedly".into());
            }
        }
        Err("timed out waiting for expected uc3 reply".into())
    };

    // 1. Control channel: UC3H_LIST + UC3H_INSTALL_REQ(org.gnome.Calculator)
    let mut ctrl = UnixStream::connect(&uc3_path).map_err(|e| e.to_string())?;
    let mut cbuf = Vec::new();
    ctrl.write_all(&pack_host_msg(UC3H_LIST, 0, &[]))
        .map_err(|e| e.to_string())?;
    let list_rep = step_until(
        sup,
        &mut ctrl,
        &mut cbuf,
        &|m| m.msg_type == UC3H_LIST_REPLY,
        Duration::from_secs(15),
    )?;
    println!(
        "VERIFY_LIST count={} bytes={}",
        list_rep.flags,
        list_rep.payload.len()
    );

    let fp = b"org.gnome.Calculator";
    let mut ireq = vec![1u8, fp.len() as u8];
    ireq.extend_from_slice(fp);
    ctrl.write_all(&pack_host_msg(UC3H_INSTALL_REQ, 0, &ireq))
        .map_err(|e| e.to_string())?;
    let irep = step_until(
        sup,
        &mut ctrl,
        &mut cbuf,
        &|m| m.msg_type == UC3H_INSTALL_REPLY,
        Duration::from_secs(180),
    )?;
    if irep.flags != 0 || irep.payload.first() != Some(&1) {
        return Err(format!("UC3H_INSTALL_REQ failed: flags={}", irep.flags));
    }
    println!(
        "VERIFY_INSTALL_REPLY ok payload_bytes={}",
        irep.payload.len()
    );

    // 2. Graphical open + frame + resize + close for Firefox, Geany, and Flatpak Calculator.
    for app in ["firefox", "geany", "org.gnome.calculator"] {
        let mut s = UnixStream::connect(&uc3_path).map_err(|e| e.to_string())?;
        let mut sbuf = Vec::new();
        let ab = app.as_bytes();
        let mut open_p = Vec::with_capacity(14 + ab.len());
        open_p.extend_from_slice(&1u32.to_be_bytes());
        open_p.extend_from_slice(&1u32.to_be_bytes());
        open_p.extend_from_slice(&640u16.to_be_bytes());
        open_p.extend_from_slice(&480u16.to_be_bytes());
        open_p.push(32);
        open_p.push(ab.len() as u8);
        open_p.extend_from_slice(ab);
        s.write_all(&pack_host_msg(UC3H_OPEN, 0, &open_p))
            .map_err(|e| e.to_string())?;

        let frame = step_until(
            sup,
            &mut s,
            &mut sbuf,
            &|m| m.msg_type == UC3H_FRAME || m.msg_type == UC3H_CLOSED,
            Duration::from_secs(30),
        )?;
        if frame.msg_type != UC3H_FRAME {
            return Err(format!("app {app} closed before first frame"));
        }
        let rev = u32::from_be_bytes([
            frame.payload[0],
            frame.payload[1],
            frame.payload[2],
            frame.payload[3],
        ]);
        let frame_flags = u16::from_be_bytes([frame.payload[8], frame.payload[9]]);
        let mut px0 = Vec::new();
        if (frame_flags & crate::protocol::UC3H_FRAME_SHM) != 0 {
            if let Some(&nlen) = frame.payload.get(12) {
                let end = 13 + nlen as usize;
                if let Some(name) = frame
                    .payload
                    .get(13..end)
                    .and_then(|b| std::str::from_utf8(b).ok())
                {
                    if let Ok(bytes) = std::fs::read(rt_dir.join(name)) {
                        px0 = bytes[..bytes.len().min(4)].to_vec();
                    }
                }
            }
        } else {
            px0 = frame.payload[20..24.min(frame.payload.len())].to_vec();
        }
        println!(
            "VERIFY_FRAME app={app} rev={rev} bytes={} px0={:02x?}",
            frame.payload.len(),
            px0
        );
        s.write_all(&pack_host_msg(UC3H_PRESENT, 0, &rev.to_be_bytes()))
            .map_err(|e| e.to_string())?;

        if app == "geany" {
            let mut rsz = [0u8; 6];
            rsz[0..2].copy_from_slice(&720u16.to_be_bytes());
            rsz[2..4].copy_from_slice(&520u16.to_be_bytes());
            rsz[4] = 32;
            s.write_all(&pack_host_msg(UC3H_RESIZE, 1, &rsz))
                .map_err(|e| e.to_string())?;
            let rrep = step_until(
                sup,
                &mut s,
                &mut sbuf,
                &|m| m.msg_type == UC3H_RESIZED,
                Duration::from_secs(10),
            )?;
            let rw = u16::from_be_bytes([rrep.payload[0], rrep.payload[1]]);
            let rh = u16::from_be_bytes([rrep.payload[2], rrep.payload[3]]);
            println!("VERIFY_RESIZED app={app} size={rw}x{rh}");

            s.write_all(&pack_host_msg(UC3H_PAUSE, 0, &[1]))
                .map_err(|e| e.to_string())?;
            s.write_all(&pack_host_msg(UC3H_PAUSE, 0, &[0]))
                .map_err(|e| e.to_string())?;
        }
        s.write_all(&pack_host_msg(UC3H_CLOSE, 0, &[]))
            .map_err(|e| e.to_string())?;
        let drain_until = Instant::now() + Duration::from_millis(200);
        while Instant::now() < drain_until {
            sup.step(20)?;
        }
    }

    // 3. Uninstall org.gnome.Calculator cleanly.
    let mut ureq = vec![0u8, fp.len() as u8];
    ureq.extend_from_slice(fp);
    ctrl.write_all(&pack_host_msg(UC3H_INSTALL_REQ, 0, &ureq))
        .map_err(|e| e.to_string())?;
    let urep = step_until(
        sup,
        &mut ctrl,
        &mut cbuf,
        &|m| m.msg_type == UC3H_INSTALL_REPLY,
        Duration::from_secs(60),
    )?;
    if urep.flags != 0 || urep.payload.first() != Some(&1) {
        return Err(format!("uninstall failed: flags={}", urep.flags));
    }
    println!("UC_SUPERVISOR_LIVE_VERIFY_PASS=1");
    Ok(())
}

fn spawn_stdin_watcher(
    approval_channel: bool,
) -> (Arc<AtomicBool>, Option<mpsc::Receiver<ApprovalDecision>>) {
    let eof_flag = Arc::new(AtomicBool::new(false));
    let eof_watch = Arc::clone(&eof_flag);
    let (approval_tx, approval_rx) = mpsc::channel::<ApprovalDecision>();
    std::thread::spawn(move || {
        let mut reader = std::io::BufReader::new(std::io::stdin());
        let mut line = String::new();
        loop {
            line.clear();
            match reader.read_line(&mut line) {
                Ok(0) | Err(_) => {
                    eof_watch.store(true, Ordering::SeqCst);
                    break;
                }
                Ok(_) => {
                    if let Some(rest) = line.trim().strip_prefix("APPROVAL_RES ") {
                        if let Ok(v) = serde_json::from_str::<serde_json::Value>(rest) {
                            if let (Some(id), Some(approved)) = (
                                v.get("id").and_then(|x| x.as_u64()),
                                v.get("approved").and_then(|x| x.as_bool()),
                            ) {
                                let _ = approval_tx.send(ApprovalDecision { id, approved });
                            }
                        }
                    }
                }
            }
        }
    });
    (
        eof_flag,
        if approval_channel {
            Some(approval_rx)
        } else {
            None
        },
    )
}

fn boot_checked_vm(vm_cfg: &VmConfig) -> Result<RunningAppliance, String> {
    let vm = RunningAppliance::boot(vm_cfg)?;
    if !vm.pkg_hello.ok || !vm.pkg_hello.distro.contains("debian 13") {
        return Err(format!("unexpected guest distro: {}", vm.pkg_hello.distro));
    }
    eprintln!(
        "uc-supervisor guest ready mux_hello={:?} distro={:?} zram={} audio={}",
        vm.mux_hello, vm.pkg_hello.distro, vm.pkg_hello.zram_active, vm.pkg_hello.audio_ready
    );
    Ok(vm)
}

fn acquire_runtime_lock(runtime_dir: &Path) -> Result<std::fs::File, String> {
    std::fs::create_dir_all(runtime_dir)
        .map_err(|e| format!("create runtime dir {}: {e}", runtime_dir.display()))?;
    let lock_path = runtime_dir.join("uc3.lock");
    let file = std::fs::OpenOptions::new()
        .read(true)
        .write(true)
        .create(true)
        .truncate(false)
        .open(&lock_path)
        .map_err(|e| format!("open runtime lock {}: {e}", lock_path.display()))?;
    let deadline = Instant::now() + Duration::from_secs(15);
    loop {
        let rc = unsafe { libc::flock(file.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) };
        if rc == 0 {
            return Ok(file);
        }
        let err = std::io::Error::last_os_error();
        if err.kind() == std::io::ErrorKind::WouldBlock && Instant::now() < deadline {
            std::thread::sleep(Duration::from_millis(50));
            continue;
        }
        return Err(format!("lock runtime dir {}: {err}", lock_path.display()));
    }
}

fn run_lazy_loop(args: &Args, vm_cfg: &VmConfig) {
    let _runtime_lock = acquire_runtime_lock(&args.runtime_dir).unwrap_or_else(|e| {
        eprintln!("uc-supervisor lock error: {e}");
        std::process::exit(1);
    });
    let (uc3_path, listener) = bind_uc3_listener(&args.runtime_dir).unwrap_or_else(|e| {
        eprintln!("uc-supervisor listener error: {e}");
        std::process::exit(1);
    });
    if let Err(e) = listener.set_nonblocking(true) {
        eprintln!("uc-supervisor listener nonblocking error: {e}");
        let _ = std::fs::remove_file(&uc3_path);
        std::process::exit(1);
    }
    let (eof_flag, mut approval_rx) = spawn_stdin_watcher(args.approval_channel);
    println!("READY {}", args.runtime_dir.display());
    let _ = std::io::stdout().flush();

    while !STOP_FLAG.load(Ordering::SeqCst) && !eof_flag.load(Ordering::SeqCst) {
        let mut pending = Vec::new();
        while !STOP_FLAG.load(Ordering::SeqCst) && !eof_flag.load(Ordering::SeqCst) {
            let mut pfd = libc::pollfd {
                fd: listener.as_raw_fd(),
                events: libc::POLLIN,
                revents: 0,
            };
            let rc = unsafe { libc::poll(&mut pfd, 1, 50) };
            if rc > 0 && (pfd.revents & libc::POLLIN) != 0 {
                loop {
                    match listener.accept() {
                        Ok((stream, _)) => pending.push(stream),
                        Err(e) if e.kind() == std::io::ErrorKind::WouldBlock => break,
                        Err(e) => {
                            eprintln!("uc-supervisor dormant accept error: {e}");
                            break;
                        }
                    }
                }
                if !pending.is_empty() {
                    break;
                }
            }
        }
        if STOP_FLAG.load(Ordering::SeqCst) || eof_flag.load(Ordering::SeqCst) || pending.is_empty()
        {
            break;
        }

        let vm = match boot_checked_vm(vm_cfg) {
            Ok(vm) => vm,
            Err(e) => {
                eprintln!("uc-supervisor lazy boot error: {e}");
                drop(pending);
                continue;
            }
        };
        let listener_dup = match listener.try_clone() {
            Ok(l) => l,
            Err(e) => {
                eprintln!("uc-supervisor listener clone error: {e}");
                drop(pending);
                drop(vm);
                break;
            }
        };
        let mux_clone = match vm.mux_stream.try_clone() {
            Ok(m) => m,
            Err(e) => {
                eprintln!("uc-supervisor mux clone error: {e}");
                drop(pending);
                drop(vm);
                continue;
            }
        };
        let mut sup = match MuxSupervisor::new(
            listener_dup,
            mux_clone,
            vm.pkg_socket.clone(),
            SupervisorConfig {
                state_dir: args.runtime_dir.clone(),
                auto_approve_install: args.auto_approve_install,
                approval_channel: args.approval_channel,
                manifest: default_manifest(),
            },
        ) {
            Ok(s) => s,
            Err(e) => {
                eprintln!("uc-supervisor init error: {e}");
                drop(pending);
                drop(vm);
                continue;
            }
        };
        if let Some(rx) = approval_rx.take() {
            sup.set_approval_rx(rx);
        }
        sup.trigger_manifest_sync();
        for stream in pending {
            sup.adopt_client(stream);
        }
        let _print_worker = args.prints_dir.clone().map(|pd| {
            let pw = PrintWorker::spawn(vm.print_socket.clone(), pd);
            sup.set_print_activity(pw.active_flag());
            pw
        });

        let mut idle_since: Option<Instant> = None;
        while !STOP_FLAG.load(Ordering::SeqCst) && !eof_flag.load(Ordering::SeqCst) {
            if let Err(e) = sup.step(50) {
                eprintln!("uc-supervisor active loop ended: {e}");
                break;
            }
            if sup.has_activity() {
                idle_since = None;
            } else if args.idle_timeout_secs > 0 {
                let started = idle_since.get_or_insert_with(Instant::now);
                if started.elapsed() >= Duration::from_secs(args.idle_timeout_secs) {
                    eprintln!(
                        "uc-supervisor idle timeout ({}s) reached; stopping Linux VM",
                        args.idle_timeout_secs
                    );
                    break;
                }
            }
        }
        if args.approval_channel {
            approval_rx = sup.take_approval_rx();
        }
        drop(_print_worker);
        drop(sup);
        drop(vm);
    }

    let _ = std::fs::remove_file(&uc3_path);
}

fn main() {
    let mut args = std::env::args_os().skip(1);
    if args.next().as_deref() == Some(std::ffi::OsStr::new("--watch-qemu")) {
        let Some(program) = args.next() else {
            std::process::exit(2)
        };
        let mut command = std::process::Command::new(program);
        command.args(args);
        std::process::exit(vm::watch_qemu(command).unwrap_or_else(|e| {
            eprintln!("QEMU watchdog: {e}");
            1
        }));
    }
    let args = match parse_args() {
        Ok(a) => a,
        Err(e) => {
            eprintln!("uc-supervisor: {e}");
            std::process::exit(2);
        }
    };
    unsafe {
        libc::signal(libc::SIGINT, on_signal as *const () as libc::sighandler_t);
        libc::signal(libc::SIGTERM, on_signal as *const () as libc::sighandler_t);
    }

    let vm_cfg = VmConfig {
        appliance_dir: args.appliance.clone(),
        build_dir: args.build.clone(),
        runtime_dir: args.runtime_dir.clone(),
        audio: args.audio,
        online: args.online,
        ram_mb: if args.backend == VmBackend::Krun { 2048 } else { 1536 },
        cpus: 4,
        backend: args.backend,
        gpu: args.gpu,
        vk_icd: args.vk_icd,
        gpu_shm_mb: args.gpu_shm_mb,
    };

    if args.lazy {
        run_lazy_loop(&args, &vm_cfg);
        return;
    }

    let _runtime_lock = acquire_runtime_lock(&args.runtime_dir).unwrap_or_else(|e| {
        eprintln!("uc-supervisor lock error: {e}");
        std::process::exit(1);
    });
    let vm = boot_checked_vm(&vm_cfg).unwrap_or_else(|e| {
        eprintln!("uc-supervisor boot error: {e}");
        std::process::exit(1);
    });

    let (uc3_path, listener) = bind_uc3_listener(&args.runtime_dir).unwrap_or_else(|e| {
        eprintln!("uc-supervisor listener error: {e}");
        std::process::exit(1);
    });
    let mux_clone = vm.mux_stream.try_clone().unwrap_or_else(|e| {
        eprintln!("uc-supervisor mux clone: {e}");
        std::process::exit(1);
    });
    let mut sup = MuxSupervisor::new(
        listener,
        mux_clone,
        vm.pkg_socket.clone(),
        SupervisorConfig {
            state_dir: args.runtime_dir.clone(),
            auto_approve_install: args.auto_approve_install,
            approval_channel: args.approval_channel,
            manifest: default_manifest(),
        },
    )
    .unwrap_or_else(|e| {
        eprintln!("uc-supervisor init error: {e}");
        std::process::exit(1);
    });

    sup.trigger_manifest_sync();

    let _print_worker = args.prints_dir.clone().map(|pd| {
        let pw = PrintWorker::spawn(vm.print_socket.clone(), pd);
        sup.set_print_activity(pw.active_flag());
        pw
    });

    if args.verify_live {
        if let Err(e) = run_live_self_verify(&args.runtime_dir, &mut sup) {
            eprintln!("uc-supervisor live verify failed: {e}");
            let _ = std::fs::remove_file(&uc3_path);
            drop(vm);
            std::process::exit(1);
        }
        let _ = std::fs::remove_file(&uc3_path);
        drop(vm);
        return;
    }

    // Watch stdin EOF (Tauri lifecycle ownership contract) and optional APPROVAL_RES lines.
    let (eof_flag, approval_rx) = spawn_stdin_watcher(args.approval_channel);
    if let Some(rx) = approval_rx {
        sup.set_approval_rx(rx);
    }

    println!("READY {}", args.runtime_dir.display());
    let _ = std::io::stdout().flush();
    while !STOP_FLAG.load(Ordering::SeqCst) && !eof_flag.load(Ordering::SeqCst) {
        if let Err(e) = sup.step(50) {
            eprintln!("uc-supervisor loop ended: {e}");
            break;
        }
    }
    let _ = std::fs::remove_file(&uc3_path);
    drop(vm);
}

#[cfg(test)]
mod tests {
    use super::*;

    fn base_args() -> Vec<String> {
        [
            "--appliance",
            "/tmp/app",
            "--build",
            "/tmp/build",
            "--runtime-dir",
            "/tmp/rt",
        ]
        .into_iter()
        .map(String::from)
        .collect()
    }

    #[test]
    fn parse_args_supports_lazy_and_idle_timeout() {
        let def = parse_args_from(base_args()).unwrap();
        assert!(!def.lazy);
        assert_eq!(def.idle_timeout_secs, 300);

        let mut lazy_args = base_args();
        lazy_args.extend(["--lazy".into(), "--idle-timeout".into(), "45".into()]);
        let lazy = parse_args_from(lazy_args).unwrap();
        assert!(lazy.lazy);
        assert_eq!(lazy.idle_timeout_secs, 45);

        let mut zero_args = base_args();
        zero_args.extend(["--lazy".into(), "--idle-timeout=0".into()]);
        let zero = parse_args_from(zero_args).unwrap();
        assert!(zero.lazy);
        assert_eq!(zero.idle_timeout_secs, 0);

        let mut conflict = base_args();
        conflict.extend(["--lazy".into(), "--verify-live".into()]);
        assert!(parse_args_from(conflict).is_err());
    }

    #[test]
    fn acquire_runtime_lock_serializes_rebind_until_dropped() {
        let dir = std::env::temp_dir().join(format!("uc-rt-lock-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let guard = acquire_runtime_lock(&dir).unwrap();
        // Contending non-blocking flock must fail with EWOULDBLOCK while guard is held.
        let second = std::fs::OpenOptions::new()
            .read(true)
            .write(true)
            .open(dir.join("uc3.lock"))
            .unwrap();
        let rc = unsafe { libc::flock(second.as_raw_fd(), libc::LOCK_EX | libc::LOCK_NB) };
        assert_eq!(rc, -1);
        drop(second);
        drop(guard);
        let guard2 = acquire_runtime_lock(&dir).unwrap();
        drop(guard2);
        let _ = std::fs::remove_dir_all(&dir);
    }
}
